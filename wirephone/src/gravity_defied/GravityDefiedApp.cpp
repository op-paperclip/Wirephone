#include "../../config.h"

#ifdef BUILD_GAMES
/*
 * WiPhone application adapter for Gravity Defied.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0. The original game's
 * artwork and levels belong to Codebrew Software and are not covered by it.
 */
#include "GravityDefiedApp.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "assets/GravityImageBlitter.h"
#include "assets/GravityImages.h"

extern uint32_t wiPhoneHeldKeys();

namespace {
const char* const PROGRESS_FILE = "/gravity.ini";
const char* const RECORDS_FILE = "/gravity_records.ini";
const char* const CONFIG_FILE = "/gravity_config.ini";
const char* const SET_NAMES[] = { "Easy", "Medium", "Pro" };
const char* const LEAGUE_NAMES[] = { "100cc", "175cc", "220cc", "325cc" };
const char* const OPEN_FIELDS[] = { "open0", "open1", "open2" };
const char* const DONE_FIELDS[] = { "done0", "done1", "done2" };
const char* const SELECTED_FIELDS[] = { "selected0", "selected1", "selected2" };
const size_t FRAME_BUFFER_BYTES =
    (240u * 320u + 1u) * sizeof(uint16_t);
const uint32_t RENDER_PERIOD_US = 45000;
const uint32_t RIDE_TIMER_PERIOD_MS = 5;
const uint32_t PERFORMANCE_SAMPLE_INTERVALS = 300;
const uint32_t PERFORMANCE_MIN_FPS_MILLI = 22000;
const uint32_t PERFORMANCE_MAX_FPS_MILLI = 22400;

int movedChoice(int choice, int count, EventType event)
{
  int direction = event == WIPHONE_KEY_DOWN ? 1 : -1;
  return (choice + direction + count) % count;
}

EventType menuNavigationEvent(EventType event)
{
  switch (event) {
  case '2':
    return WIPHONE_KEY_UP;
  case '8':
    return WIPHONE_KEY_DOWN;
  case '4':
    return WIPHONE_KEY_LEFT;
  case '6':
    return WIPHONE_KEY_RIGHT;
  case '5':
    return WIPHONE_KEY_OK;
  case '0':
    return WIPHONE_KEY_BACK;
  default:
    return event;
  }
}

uint32_t rideKeyMask(EventType event)
{
  static const uint32_t NUMERIC_MASKS[] = {
    WIPHONE_KEY_MASK_0, WIPHONE_KEY_MASK_1, WIPHONE_KEY_MASK_2,
    WIPHONE_KEY_MASK_3, WIPHONE_KEY_MASK_4, WIPHONE_KEY_MASK_5,
    WIPHONE_KEY_MASK_6, WIPHONE_KEY_MASK_7, WIPHONE_KEY_MASK_8,
    WIPHONE_KEY_MASK_9
  };
  if (event >= '1' && event <= '9') {
    return NUMERIC_MASKS[event - '0'];
  }
  if (event == WIPHONE_KEY_UP) {
    return WIPHONE_KEY_MASK_UP;
  }
  if (event == WIPHONE_KEY_DOWN) {
    return WIPHONE_KEY_MASK_DOWN;
  }
  if (event == WIPHONE_KEY_LEFT) {
    return WIPHONE_KEY_MASK_LEFT;
  }
  if (event == WIPHONE_KEY_RIGHT) {
    return WIPHONE_KEY_MASK_RIFHT;
  }
  return 0;
}
}

void GravityDefiedApp::PerformanceTiming::reset()
{
  count = 0;
  sumUs = 0;
  minUs = UINT32_MAX;
  maxUs = 0;
}

void GravityDefiedApp::PerformanceTiming::add(uint32_t durationUs)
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

uint32_t GravityDefiedApp::PerformanceTiming::reportedMin() const
{
  return count == 0 ? 0 : minUs;
}

bool GravityDefiedApp::handlesScreenPush() const
{
  return pipelineActive || pipelineCleanupPending;
}

void GravityDefiedApp::resetPerformanceCounters()
{
  completedFrames = 0;
  memset(recentCompletions, 0, sizeof(recentCompletions));
  recentCompletionCount = 0;
  recentCompletionNext = 0;
  displayedFpsMilli = 0;
  lastLcdDurationUs = 0;
  nextRenderDeadlineUs = 0;
  renderDeadlineValid = false;
  pendingRenderTimingValid = false;
  inFlightRenderTimingValid = false;
}

bool GravityDefiedApp::startPerformanceSample(const char*& error)
{
  if (view != RIDE || session == NULL || !pipelineActive ||
      pipelineCleanupPending) {
    error = "GRAVITY_RIDE_REQUIRED";
    return false;
  }
  if (performanceSampleActive || performanceSampleReady) {
    error = "GAME_FPS_BUSY";
    return false;
  }
  performanceSampleActive = true;
  performanceSampleReady = false;
  performanceSamplePassed = false;
  performanceSampleError = "NONE";
  performanceFirstCompletionAt = 0;
  performanceLastCompletionAt = 0;
  performanceIntervals = 0;
  performanceFrames = 0;
  performanceRender.reset();
  performanceLcd.reset();
  performanceLateCount = 0;
  performanceLateSumUs = 0;
  performanceLateMaxUs = 0;
  error = NULL;
  return true;
}

void GravityDefiedApp::clearPerformanceSample()
{
  performanceSampleActive = false;
  performanceSampleReady = false;
  performanceSamplePassed = false;
  performanceSampleError = "NONE";
}

bool GravityDefiedApp::acquireRidePipeline(const char*& error)
{
  if (pipelineActive) {
    error = NULL;
    return true;
  }
  if (pipelineCleanupPending || !displayPipeline.isSafe()) {
    error = pipelineError != NULL ? pipelineError : "DISPLAY_CLEANUP";
    return false;
  }
  if (!lcd.isSprite() || lcd.width() != 240 || lcd.height() != 320) {
    error = "DISPLAY_UNSUPPORTED";
    return false;
  }

  rideSprite = static_cast<TFT_eSprite*>(&lcd);
  originalFrameBuffer = static_cast<uint8_t*>(rideSprite->frameBuffer(1));
  if (originalFrameBuffer == NULL) {
    rideSprite = NULL;
    error = "FRAMEBUFFER_UNAVAILABLE";
    return false;
  }

  alternateFrameBuffer = static_cast<uint8_t*>(heap_caps_malloc(
      FRAME_BUFFER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (alternateFrameBuffer == NULL) {
    originalFrameBuffer = NULL;
    rideSprite = NULL;
    error = "FRAMEBUFFER_MEMORY";
    return false;
  }
  transferFrameBuffer = alternateFrameBuffer;

  if (!displayPipeline.begin(GRAVITY_DISPLAY_SPI_FREQUENCY, error)) {
    pipelineError = error;
    if (displayPipeline.isSafe()) {
      heap_caps_free(alternateFrameBuffer);
      alternateFrameBuffer = NULL;
      transferFrameBuffer = NULL;
      originalFrameBuffer = NULL;
      rideSprite = NULL;
    } else {
      pipelineCleanupPending = true;
    }
    return false;
  }

  pipelineActive = true;
  pipelineCleanupPending = false;
  pipelineError = NULL;
  resetPerformanceCounters();
  error = NULL;
  return true;
}

bool GravityDefiedApp::releaseRidePipeline(const char*& error)
{
  error = NULL;
  if (!pipelineActive && !pipelineCleanupPending &&
      alternateFrameBuffer == NULL && displayPipeline.isSafe()) {
    return true;
  }

  bool completed = false;
  uint32_t durationUs = 0;
  if (!displayPipeline.end(error, &completed, &durationUs)) {
    if (completed) {
      recordCompletedFrame(displayPipeline.lastCompletionAtUs(), durationUs);
    }
    pipelineError = error;
    pipelineCleanupPending = true;
    return false;
  }
  if (completed) {
    recordCompletedFrame(displayPipeline.lastCompletionAtUs(), durationUs);
  }

  if (rideSprite != NULL && originalFrameBuffer != NULL) {
    uint8_t* current = static_cast<uint8_t*>(rideSprite->frameBuffer(1));
    if (current != originalFrameBuffer) {
      if (current != alternateFrameBuffer ||
          rideSprite->swapFrameBufferForGravity(originalFrameBuffer) != current ||
          rideSprite->frameBuffer(1) != originalFrameBuffer) {
        error = "FRAMEBUFFER_RESTORE";
        pipelineError = error;
        pipelineCleanupPending = true;
        return false;
      }
    }
  }

  if (alternateFrameBuffer != NULL) {
    heap_caps_free(alternateFrameBuffer);
  }
  rideSprite = NULL;
  originalFrameBuffer = NULL;
  alternateFrameBuffer = NULL;
  transferFrameBuffer = NULL;
  pipelineActive = false;
  pipelineCleanupPending = false;
  pipelineError = NULL;
  error = NULL;
  return true;
}

bool GravityDefiedApp::pollRideCompletion(const char*& error)
{
  if (!pipelineActive || !displayPipeline.isBusy()) {
    error = NULL;
    return true;
  }
  bool completed = false;
  uint32_t durationUs = 0;
  if (!displayPipeline.poll(completed, durationUs, error)) {
    pipelineError = error;
    pipelineCleanupPending = true;
    return false;
  }
  if (completed) {
    recordCompletedFrame(displayPipeline.lastCompletionAtUs(), durationUs);
  }
  return true;
}

bool GravityDefiedApp::submitRenderedFrame(const char*& error)
{
  if (!pipelineActive || rideSprite == NULL ||
      transferFrameBuffer == NULL) {
    error = "DISPLAY_INACTIVE";
    return false;
  }

  if (displayPipeline.isBusy()) {
    uint32_t durationUs = 0;
    if (!displayPipeline.wait(1000, durationUs, error)) {
      pipelineError = error;
      pipelineCleanupPending = true;
      return false;
    }
    recordCompletedFrame(displayPipeline.lastCompletionAtUs(), durationUs);
  }

  uint8_t* current = static_cast<uint8_t*>(rideSprite->frameBuffer(1));
  uint8_t* replacement = transferFrameBuffer;
  if ((current != originalFrameBuffer && current != alternateFrameBuffer) ||
      (replacement != originalFrameBuffer &&
       replacement != alternateFrameBuffer) || current == replacement) {
    error = "FRAMEBUFFER_OWNERSHIP";
    pipelineError = error;
    pipelineCleanupPending = true;
    return false;
  }

  void* rendered = rideSprite->swapFrameBufferForGravity(replacement);
  if (rendered != current) {
    error = "FRAMEBUFFER_SWAP";
    pipelineError = error;
    pipelineCleanupPending = true;
    return false;
  }
  if (!displayPipeline.submit(current, error)) {
    void* rolledBack = rideSprite->swapFrameBufferForGravity(current);
    if (rolledBack != replacement) {
      error = "FRAMEBUFFER_RESTORE";
    }
    pipelineError = error;
    pipelineCleanupPending = true;
    return false;
  }

  transferFrameBuffer = current;
  inFlightRenderTimingValid = pendingRenderTimingValid;
  inFlightRenderDurationUs = pendingRenderDurationUs;
  inFlightRenderLatenessUs = pendingRenderLatenessUs;
  pendingRenderTimingValid = false;
  error = NULL;
  return true;
}

void GravityDefiedApp::recordCompletedFrame(uint32_t completedAtUs,
                                            uint32_t durationUs)
{
  ++completedFrames;
  lastLcdDurationUs = durationUs;
  recentCompletions[recentCompletionNext] = completedAtUs;
  recentCompletionNext =
      static_cast<uint8_t>((recentCompletionNext + 1) % 21);
  if (recentCompletionCount < 21) {
    ++recentCompletionCount;
  }
  if (recentCompletionCount >= 2) {
    uint8_t oldest = static_cast<uint8_t>(
        (recentCompletionNext + 21 - recentCompletionCount) % 21);
    uint8_t newest = static_cast<uint8_t>((recentCompletionNext + 20) % 21);
    uint32_t elapsedUs = recentCompletions[newest] - recentCompletions[oldest];
    if (elapsedUs != 0) {
      displayedFpsMilli = static_cast<uint32_t>(
          static_cast<uint64_t>(recentCompletionCount - 1) * 1000000000ULL /
          elapsedUs);
    }
  }

  if (performanceSampleActive) {
    if (performanceFirstCompletionAt == 0) {
      performanceFirstCompletionAt = completedAtUs;
      performanceLastCompletionAt = completedAtUs;
      performanceRender.reset();
      performanceLcd.reset();
      performanceFrames = 0;
      performanceLateCount = 0;
      performanceLateSumUs = 0;
      performanceLateMaxUs = 0;
    } else {
      performanceLastCompletionAt = completedAtUs;
      ++performanceIntervals;
      performanceLcd.add(durationUs);
      if (inFlightRenderTimingValid) {
        ++performanceFrames;
        performanceRender.add(inFlightRenderDurationUs);
        if (inFlightRenderLatenessUs != 0) {
          ++performanceLateCount;
          performanceLateSumUs += inFlightRenderLatenessUs;
          if (inFlightRenderLatenessUs > performanceLateMaxUs) {
            performanceLateMaxUs = inFlightRenderLatenessUs;
          }
        }
      }
      if (performanceIntervals >= PERFORMANCE_SAMPLE_INTERVALS) {
        performanceSampleActive = false;
        performanceSampleReady = true;
        uint32_t wallUs =
            performanceLastCompletionAt - performanceFirstCompletionAt;
        uint64_t scaledIntervals =
            static_cast<uint64_t>(performanceIntervals) * 1000000000ULL;
        bool tooSlow = scaledIntervals <
            static_cast<uint64_t>(wallUs) * PERFORMANCE_MIN_FPS_MILLI;
        bool tooFast = scaledIntervals >
            static_cast<uint64_t>(wallUs) * PERFORMANCE_MAX_FPS_MILLI;
        performanceSamplePassed =
            performanceFrames == PERFORMANCE_SAMPLE_INTERVALS &&
            performanceRender.count == PERFORMANCE_SAMPLE_INTERVALS &&
            performanceLcd.count == PERFORMANCE_SAMPLE_INTERVALS &&
            !tooSlow && !tooFast;
        performanceSampleError = performanceSamplePassed
            ? "NONE" : (tooSlow ? "FPS_LOW" :
                        (tooFast ? "FPS_HIGH" : "FRAME_COUNT"));
      }
    }
  }
  inFlightRenderTimingValid = false;
}

void GravityDefiedApp::recordRenderedFrame(uint32_t startedAtUs,
                                           uint32_t durationUs)
{
  uint32_t latenessUs = 0;
  if (!renderDeadlineValid) {
    nextRenderDeadlineUs = startedAtUs + RENDER_PERIOD_US;
    renderDeadlineValid = true;
  } else {
    int32_t difference = static_cast<int32_t>(startedAtUs - nextRenderDeadlineUs);
    if (difference > 0) {
      latenessUs = static_cast<uint32_t>(difference);
    }
    nextRenderDeadlineUs += RENDER_PERIOD_US;
  }

  pendingRenderTimingValid = true;
  pendingRenderDurationUs = durationUs;
  pendingRenderLatenessUs = latenessUs;
}

void GravityDefiedApp::drawPerformanceOverlay()
{
  if (!showFpsCounter) {
    return;
  }
  char fps[20];
  char lcdTime[20];
  snprintf(fps, sizeof(fps), "FPS %u.%u",
           static_cast<unsigned>(displayedFpsMilli / 1000),
           static_cast<unsigned>((displayedFpsMilli % 1000) / 100));
  snprintf(lcdTime, sizeof(lcdTime), "LCD %u.%u ms",
           static_cast<unsigned>(lastLcdDurationUs / 1000),
           static_cast<unsigned>((lastLcdDurationUs % 1000) / 100));
  lcd.fillRect(150, 278, 90, 42, TFT_BLACK);
  lcd.setTextDatum(TL_DATUM);
  lcd.setTextColor(TFT_GREEN, TFT_BLACK);
  lcd.drawString(fps, 154, 282, 1);
  lcd.drawString(lcdTime, 154, 299, 1);
}

void GravityDefiedApp::failPerformanceSample(const char* error)
{
  if (performanceSampleActive) {
    performanceSampleActive = false;
    performanceSampleReady = true;
    performanceSamplePassed = false;
    performanceSampleError = error != NULL ? error : "DISPLAY_FAILED";
  }
}

GravityDefiedApp::GravityDefiedApp(LCD& display, ControlState& state)
  : WiPhoneApp(display, state), session(NULL), view(MAIN_MENU),
    optionsReturn(MAIN_MENU), helpReturn(MAIN_MENU), noticeReturn(MAIN_MENU),
    pendingAction(CLEAR_RECORDS), noticeType(LOCKED_SELECTION),
    selectedSet(0), selectedTrack(0), selectedLeague(0),
    maxUnlockedLeague(0), showFpsCounter(false), rideSprite(NULL),
    originalFrameBuffer(NULL), alternateFrameBuffer(NULL),
    transferFrameBuffer(NULL), pipelineActive(false),
    pipelineCleanupPending(false), pipelineError(NULL), completedFrames(0),
    recentCompletionCount(0), recentCompletionNext(0), displayedFpsMilli(0),
    lastLcdDurationUs(0), nextRenderDeadlineUs(0), renderDeadlineValid(false),
    pendingRenderTimingValid(false), pendingRenderDurationUs(0),
    pendingRenderLatenessUs(0), inFlightRenderTimingValid(false),
    inFlightRenderDurationUs(0), inFlightRenderLatenessUs(0),
    performanceSampleActive(false), performanceSampleReady(false),
    performanceSamplePassed(false), performanceSampleError("NONE"),
    performanceFirstCompletionAt(0), performanceLastCompletionAt(0),
    performanceIntervals(0), performanceFrames(0), performanceLateCount(0),
    performanceLateSumUs(0), performanceLateMaxUs(0),
    menuBenchmarkActive(false), finishTimeMs(0), finishRank(-1), nameCursor(0),
    resultChoice(0), scoreLeague(0), mainChoice(0), pauseChoice(0),
    optionsChoice(0), helpChoice(0), helpPage(0), confirmChoice(0),
    finishHandled(false), finishUnlockedTrack(false),
    finishUnlockedLeague(false), progressDirty(false), recordsDirty(false),
    configDirty(false), testLevelActive(false), testPreviousSet(0),
    testPreviousTrack(0), testPreviousLeague(0)
{
  controlState.setInputState(InputType::Numeric);
  controlState.msAppTimerEventPeriod = 0;
  controlState.msAppTimerEventLast = millis();
  resetPerformanceCounters();
  performanceRender.reset();
  performanceLcd.reset();
  resetProgressDefaults();
  resetRecordDefaults();
  resetConfigDefaults();
  progressDirty = false;
  recordsDirty = false;
  configDirty = false;

  session = new (std::nothrow)
      GravitySession(display, display.width(), display.height());
  loadRecords();
  loadProgress();
  loadConfig();
}

GravityDefiedApp::~GravityDefiedApp()
{
  const char* ignoredError = NULL;
  releaseRidePipeline(ignoredError);
  leaveTestLevel();
  saveRecords();
  saveProgress();
  saveConfig();
  delete session;
}

#ifdef WIPHONE_TEST_HARNESS
void GravityDefiedApp::getTestState(uint8_t& appView, uint8_t& sessionState,
                                    int8_t& set, int8_t& track,
                                    int8_t& league, int8_t& openTrack,
                                    int8_t& openLeague,
                                    uint32_t& elapsedMs) const
{
  appView = static_cast<uint8_t>(view);
  sessionState = session == NULL
      ? 0xff : static_cast<uint8_t>(session->getState());
  set = static_cast<int8_t>(selectedSet);
  track = static_cast<int8_t>(selectedTrack);
  league = static_cast<int8_t>(selectedLeague);
  openTrack = selectedSet >= 0 && selectedSet < SET_COUNT
      ? static_cast<int8_t>(maxUnlockedTrack[selectedSet]) : -1;
  openLeague = static_cast<int8_t>(maxUnlockedLeague);
  elapsedMs = session == NULL ? 0 : session->getElapsedMs();
}

bool GravityDefiedApp::startLevelForTest(int set, int track, int league,
                                         uint32_t now)
{
  if (session == NULL || !session->isReady() || set < 0 || set >= SET_COUNT ||
      track < 0 || track >= session->levelCount(set) || league < 0 ||
      league >= LEAGUE_COUNT) {
    return false;
  }
  session->setSettings(gameSettings);
  if (!session->startLevel(set, track, league, now)) {
    return false;
  }
  if (!testLevelActive) {
    testPreviousSet = selectedSet;
    testPreviousTrack = selectedTrack;
    testPreviousLeague = selectedLeague;
  }
  selectedSet = set;
  selectedTrack = track;
  selectedLeague = league;
  testLevelActive = true;
  finishHandled = false;
  finishTimeMs = 0;
  finishRank = -1;
  finishUnlockedTrack = false;
  finishUnlockedLeague = false;
  resultChoice = 0;
  scoreLeague = league;
  changeView(RIDE, now);
  return true;
}

bool GravityDefiedApp::startPerformanceSampleForTest(const char*& error)
{
  return startPerformanceSample(error);
}

bool GravityDefiedApp::getPerformanceSampleForTest(
    bool& ready, bool& passed, const char*& error,
    uint32_t& intervals, uint32_t& frames, uint32_t& wallUs,
    uint32_t& renderCount, uint64_t& renderSumUs,
    uint32_t& renderMinUs, uint32_t& renderMaxUs,
    uint32_t& lcdCount, uint64_t& lcdSumUs,
    uint32_t& lcdMinUs, uint32_t& lcdMaxUs,
    uint32_t& lateCount, uint64_t& lateSumUs,
    uint32_t& lateMaxUs, uint32_t& totalCompletions) const
{
  ready = performanceSampleReady;
  passed = performanceSamplePassed;
  error = performanceSampleError;
  intervals = performanceIntervals;
  frames = performanceFrames;
  wallUs = performanceFirstCompletionAt == 0
      ? 0 : performanceLastCompletionAt - performanceFirstCompletionAt;
  renderCount = performanceRender.count;
  renderSumUs = performanceRender.sumUs;
  renderMinUs = performanceRender.reportedMin();
  renderMaxUs = performanceRender.maxUs;
  lcdCount = performanceLcd.count;
  lcdSumUs = performanceLcd.sumUs;
  lcdMinUs = performanceLcd.reportedMin();
  lcdMaxUs = performanceLcd.maxUs;
  lateCount = performanceLateCount;
  lateSumUs = performanceLateSumUs;
  lateMaxUs = performanceLateMaxUs;
  totalCompletions = completedFrames;
  return performanceSampleActive || performanceSampleReady;
}

void GravityDefiedApp::clearPerformanceSampleForTest()
{
  clearPerformanceSample();
}
#endif

void GravityDefiedApp::resetProgressDefaults()
{
  selectedSet = 0;
  selectedTrack = 0;
  selectedLeague = 0;
  maxUnlockedLeague = 0;
  maxUnlockedTrack[0] = 0;
  maxUnlockedTrack[1] = 0;
  maxUnlockedTrack[2] = -1;
  for (int set = 0; set < SET_COUNT; ++set) {
    selectedTrackBySet[set] = 0;
    completedMask[set] = 0;
  }
  memcpy(initials, "AAA", sizeof(initials));
}

void GravityDefiedApp::resetRecordDefaults()
{
  for (int league = 0; league < LEAGUE_COUNT; ++league) {
    for (int set = 0; set < SET_COUNT; ++set) {
      for (int track = 0; track < MAX_TRACKS; ++track) {
        for (int rank = 0; rank < 3; ++rank) {
          records[league][set][track][rank].elapsedMs = 0;
          memcpy(records[league][set][track][rank].name,
                 "AAA", sizeof(records[league][set][track][rank].name));
        }
      }
    }
  }
}

void GravityDefiedApp::resetConfigDefaults()
{
  gameSettings = GravitySession::Settings();
  showFpsCounter = false;
}

void GravityDefiedApp::loadProgress()
{
  if (session == NULL) {
    return;
  }

  bool migrated = false;
  IniFile ini(PROGRESS_FILE);
  if (ini.load() && !ini.isEmpty()) {
    int version = ini[0].getIntValueSafe("v", 0);
    if (version >= 1 && version <= 4) {
      selectedSet = ini[0].getIntValueSafe("set", 0);
      selectedTrack = ini[0].getIntValueSafe("track", 0);
      selectedLeague = ini[0].getIntValueSafe("league", 0);
      maxUnlockedLeague = ini[0].getIntValueSafe("openLeague", 0);
      for (int set = 0; set < SET_COUNT; ++set) {
        maxUnlockedTrack[set] = ini[0].getIntValueSafe(
            OPEN_FIELDS[set], set < 2 ? 0 : -1);
        completedMask[set] = static_cast<uint16_t>(
            ini[0].getIntValueSafe(DONE_FIELDS[set], 0));
        if (version >= 4) {
          selectedTrackBySet[set] = ini[0].getIntValueSafe(
              SELECTED_FIELDS[set], 0);
        }
      }
      if (version < 4 && selectedSet >= 0 && selectedSet < SET_COUNT) {
        selectedTrackBySet[selectedSet] = selectedTrack;
        migrated = true;
      }
      if (version >= 3) {
        const char* savedInitials = ini[0].getValueSafe("initials", "AAA");
        bool valid = savedInitials != NULL && savedInitials[0] &&
                     savedInitials[1] && savedInitials[2] &&
                     savedInitials[3] == '\0';
        for (int i = 0; valid && i < 3; ++i) {
          valid = (savedInitials[i] >= 'A' && savedInitials[i] <= 'Z') ||
                  savedInitials[i] == ' ';
        }
        if (valid) {
          memcpy(initials, savedInitials, sizeof(initials));
        }
      } else {
        migrated = true;
      }
      if (version == 2) {
        char key[24];
        for (int league = 0; league < LEAGUE_COUNT; ++league) {
          for (int set = 0; set < SET_COUNT; ++set) {
            int count = session->levelCount(set);
            if (count > MAX_TRACKS) {
              count = MAX_TRACKS;
            }
            for (int track = 0; track < count; ++track) {
              snprintf(key, sizeof(key), "best%d_%d_%d",
                       league, set, track);
              int value = ini[0].getIntValueSafe(key, 0);
              if (value > 0 && records[league][set][track][0].elapsedMs == 0) {
                insertRecord(league, set, track,
                             static_cast<uint32_t>(value), "AAA");
              }
            }
          }
        }
      }
    }
  }

  if (selectedSet < 0 || selectedSet >= SET_COUNT) {
    selectedSet = 0;
  }
  for (int set = 0; set < SET_COUNT; ++set) {
    int count = session->levelCount(set);
    if (count <= 0) {
      maxUnlockedTrack[set] = -1;
      selectedTrackBySet[set] = 0;
      completedMask[set] = 0;
      continue;
    }
    int minimum = set < 2 ? 0 : -1;
    if (maxUnlockedTrack[set] < minimum) {
      maxUnlockedTrack[set] = minimum;
    } else if (maxUnlockedTrack[set] >= count) {
      maxUnlockedTrack[set] = count - 1;
    }
    if (selectedTrackBySet[set] < 0 || selectedTrackBySet[set] >= count) {
      selectedTrackBySet[set] = 0;
    }
    uint32_t validBits = count >= 16 ? 0xffffu : ((1u << count) - 1u);
    completedMask[set] &= static_cast<uint16_t>(validBits);
  }
  selectedTrack = selectedTrackBySet[selectedSet];

  if (maxUnlockedLeague < 0) {
    maxUnlockedLeague = 0;
  } else if (maxUnlockedLeague >= LEAGUE_COUNT) {
    maxUnlockedLeague = LEAGUE_COUNT - 1;
  }
  if (selectedLeague < 0 || selectedLeague >= LEAGUE_COUNT) {
    selectedLeague = 0;
  }
  scoreLeague = selectedLeague <= maxUnlockedLeague
      ? selectedLeague : maxUnlockedLeague;

  if (migrated) {
    progressDirty = true;
    if (saveRecords()) {
      saveProgress();
    }
  }
}

bool GravityDefiedApp::saveProgress()
{
  if (!progressDirty) {
    return true;
  }
  if (selectedSet >= 0 && selectedSet < SET_COUNT) {
    selectedTrackBySet[selectedSet] = selectedTrack;
  }
  IniFile ini(PROGRESS_FILE);
  ini[0]["v"] = 4;
  ini[0]["set"] = selectedSet;
  ini[0]["track"] = selectedTrack;
  ini[0]["league"] = selectedLeague;
  ini[0]["openLeague"] = maxUnlockedLeague;
  ini[0]["initials"] = initials;
  for (int set = 0; set < SET_COUNT; ++set) {
    ini[0][OPEN_FIELDS[set]] = maxUnlockedTrack[set];
    ini[0][DONE_FIELDS[set]] = static_cast<int32_t>(completedMask[set]);
    ini[0][SELECTED_FIELDS[set]] = selectedTrackBySet[set];
  }
  if (ini.store()) {
    progressDirty = false;
    return true;
  }
  return false;
}

void GravityDefiedApp::loadRecords()
{
  IniFile ini(RECORDS_FILE);
  if (!ini.load() || ini.isEmpty() ||
      ini[0].getIntValueSafe("v", 0) != 1) {
    return;
  }

  char timeKey[28];
  char nameKey[28];
  for (int league = 0; league < LEAGUE_COUNT; ++league) {
    for (int set = 0; set < SET_COUNT; ++set) {
      int count = session == NULL ? 0 : session->levelCount(set);
      if (count > MAX_TRACKS) {
        count = MAX_TRACKS;
      }
      for (int track = 0; track < count; ++track) {
        for (int rank = 0; rank < 3; ++rank) {
          snprintf(timeKey, sizeof(timeKey), "r%d_%d_%d_%d_t",
                   league, set, track, rank);
          int elapsed = ini[0].getIntValueSafe(timeKey, 0);
          if (elapsed <= 0) {
            continue;
          }
          snprintf(nameKey, sizeof(nameKey), "r%d_%d_%d_%d_n",
                   league, set, track, rank);
          const char* savedName = ini[0].getValueSafe(nameKey, "AAA");
          insertRecord(league, set, track, static_cast<uint32_t>(elapsed),
                       savedName);
        }
      }
    }
  }
  recordsDirty = false;
}

bool GravityDefiedApp::saveRecords()
{
  if (!recordsDirty) {
    return true;
  }
  IniFile ini(RECORDS_FILE);
  ini[0]["v"] = 1;
  char timeKey[28];
  char nameKey[28];
  for (int league = 0; league < LEAGUE_COUNT; ++league) {
    for (int set = 0; set < SET_COUNT; ++set) {
      int count = session == NULL ? 0 : session->levelCount(set);
      if (count > MAX_TRACKS) {
        count = MAX_TRACKS;
      }
      for (int track = 0; track < count; ++track) {
        for (int rank = 0; rank < 3; ++rank) {
          const Record& record = records[league][set][track][rank];
          if (record.elapsedMs == 0) {
            continue;
          }
          snprintf(timeKey, sizeof(timeKey), "r%d_%d_%d_%d_t",
                   league, set, track, rank);
          snprintf(nameKey, sizeof(nameKey), "r%d_%d_%d_%d_n",
                   league, set, track, rank);
          ini[0][timeKey] = static_cast<int32_t>(record.elapsedMs);
          ini[0][nameKey] = record.name;
        }
      }
    }
  }
  if (ini.store()) {
    recordsDirty = false;
    return true;
  }
  return false;
}

void GravityDefiedApp::loadConfig()
{
  IniFile ini(CONFIG_FILE);
  if (ini.load() && !ini.isEmpty() &&
      ini[0].getIntValueSafe("v", 0) == 1) {
    gameSettings.perspective = ini[0].getIntValueSafe("perspective", 1) != 0;
    gameSettings.shadows = ini[0].getIntValueSafe("shadows", 1) != 0;
    gameSettings.driverSprite = ini[0].getIntValueSafe("driverSprite", 1) != 0;
    gameSettings.bikeSprite = ini[0].getIntValueSafe("bikeSprite", 1) != 0;
    gameSettings.lookAhead = ini[0].getIntValueSafe("lookAhead", 1) != 0;
    showFpsCounter = ini[0].getIntValueSafe("fpsCounter", 0) != 0;
    int keyset = ini[0].getIntValueSafe("keyset", 0);
    if (keyset < GravitySession::KEYSET_1 || keyset > GravitySession::KEYSET_3) {
      keyset = GravitySession::KEYSET_1;
    }
    gameSettings.keyset = static_cast<GravitySession::Keyset>(keyset);
  }
  if (session != NULL) {
    session->setSettings(gameSettings);
  }
}

bool GravityDefiedApp::saveConfig()
{
  if (!configDirty) {
    return true;
  }
  IniFile ini(CONFIG_FILE);
  ini[0]["v"] = 1;
  ini[0]["perspective"] = gameSettings.perspective ? 1 : 0;
  ini[0]["shadows"] = gameSettings.shadows ? 1 : 0;
  ini[0]["driverSprite"] = gameSettings.driverSprite ? 1 : 0;
  ini[0]["bikeSprite"] = gameSettings.bikeSprite ? 1 : 0;
  ini[0]["lookAhead"] = gameSettings.lookAhead ? 1 : 0;
  ini[0]["fpsCounter"] = showFpsCounter ? 1 : 0;
  ini[0]["keyset"] = static_cast<int32_t>(gameSettings.keyset);
  if (ini.store()) {
    configDirty = false;
    return true;
  }
  return false;
}

bool GravityDefiedApp::clearRecords()
{
  resetRecordDefaults();
  finishRank = -1;
  recordsDirty = true;
  return saveRecords();
}

bool GravityDefiedApp::fullReset()
{
  resetProgressDefaults();
  resetRecordDefaults();
  resetConfigDefaults();
  progressDirty = true;
  recordsDirty = true;
  configDirty = true;
  if (session != NULL) {
    session->setSettings(gameSettings);
  }
  bool progressSaved = saveProgress();
  bool recordsSaved = saveRecords();
  bool configSaved = saveConfig();
  return progressSaved && recordsSaved && configSaved;
}

int GravityDefiedApp::insertRecord(int league, int set, int track,
                                    uint32_t elapsedMs, const char* name)
{
  if (league < 0 || league >= LEAGUE_COUNT || set < 0 || set >= SET_COUNT ||
      track < 0 || track >= MAX_TRACKS || elapsedMs == 0) {
    return -1;
  }
  Record* table = records[league][set][track];
  int rank = 0;
  while (rank < 3 && table[rank].elapsedMs > 0 &&
         table[rank].elapsedMs <= elapsedMs) {
    ++rank;
  }
  if (rank >= 3) {
    return -1;
  }
  for (int i = 2; i > rank; --i) {
    table[i] = table[i - 1];
  }
  table[rank].elapsedMs = elapsedMs;
  memcpy(table[rank].name, "AAA", sizeof(table[rank].name));
  if (name != NULL && name[0] && name[1] && name[2]) {
    for (int i = 0; i < 3; ++i) {
      if ((name[i] >= 'A' && name[i] <= 'Z') || name[i] == ' ') {
        table[rank].name[i] = name[i];
      }
    }
  }
  recordsDirty = true;
  return rank;
}

bool GravityDefiedApp::updateFinishRecordName()
{
  if (finishRank < 0 || finishRank >= 3 || selectedLeague < 0 ||
      selectedLeague >= LEAGUE_COUNT || selectedSet < 0 ||
      selectedSet >= SET_COUNT || selectedTrack < 0 ||
      selectedTrack >= MAX_TRACKS) {
    return false;
  }
  memcpy(records[selectedLeague][selectedSet][selectedTrack][finishRank].name,
         initials, sizeof(initials));
  recordsDirty = true;
  progressDirty = true;
  bool recordsSaved = saveRecords();
  bool progressSaved = saveProgress();
  return recordsSaved && progressSaved;
}

void GravityDefiedApp::leaveTestLevel()
{
  if (!testLevelActive) {
    return;
  }
  selectedSet = testPreviousSet;
  selectedTrack = testPreviousTrack;
  selectedLeague = testPreviousLeague;
  testLevelActive = false;
}

void GravityDefiedApp::formatTime(uint32_t elapsedMs, char* destination,
                                   size_t destinationSize)
{
  unsigned seconds = elapsedMs / 1000;
  snprintf(destination, destinationSize, "%u:%02u.%02u",
           seconds / 60, seconds % 60, (elapsedMs % 1000) / 10);
}

void GravityDefiedApp::changeView(View next, uint32_t now)
{
  if (view == RIDE && next != RIDE) {
    failPerformanceSample("RIDE_ENDED");
    const char* error = NULL;
    if (!releaseRidePipeline(error)) {
      pipelineError = error;
    }
  }
  if (next == RIDE && session != NULL) {
    now = millis();
    session->prepareRide(now, wiPhoneHeldKeys());
    renderDeadlineValid = false;
    const char* error = NULL;
    if (!acquireRidePipeline(error)) {
      pipelineError = error;
      log_e("Gravity display pipeline: %s", error != NULL ? error : "INIT");
    }
  }
  view = next;
  controlState.msAppTimerEventPeriod =
      (next == RIDE || pipelineCleanupPending) ? RIDE_TIMER_PERIOD_MS : 0;
  controlState.msAppTimerEventLast = now;
}

void GravityDefiedApp::openOptions(View returnView, uint32_t now)
{
  optionsReturn = returnView;
  optionsChoice = 0;
  changeView(OPTIONS, now);
}

void GravityDefiedApp::openHelp(View returnView, uint32_t now)
{
  helpReturn = returnView;
  helpChoice = 0;
  changeView(HELP, now);
}

void GravityDefiedApp::showNotice(NoticeType type, View returnView,
                                  uint32_t now)
{
  noticeType = type;
  noticeReturn = returnView;
  changeView(NOTICE, now);
}

void GravityDefiedApp::resumeRide(uint32_t now)
{
  if (session != NULL) {
    session->resume(now);
  }
  changeView(RIDE, now);
}

bool GravityDefiedApp::startMenuBenchmark(uint32_t now, const char*& error)
{
  leaveTestLevel();
  if (session == NULL || !session->isReady() || session->levelCount(0) < 1) {
    error = "GAME_DATA_ERROR";
    return false;
  }

  testPreviousSet = selectedSet;
  testPreviousTrack = selectedTrack;
  testPreviousLeague = selectedLeague;
  selectedSet = 0;
  selectedTrack = 0;
  selectedLeague = 0;
  testLevelActive = true;
  menuBenchmarkActive = true;
  clearPerformanceSample();
  session->setSettings(gameSettings);
  if (!session->startLevel(0, 0, 0, now)) {
    menuBenchmarkActive = false;
    leaveTestLevel();
    error = "BENCHMARK_LEVEL";
    return false;
  }

  finishHandled = false;
  finishTimeMs = 0;
  finishRank = -1;
  finishUnlockedTrack = false;
  finishUnlockedLeague = false;
  changeView(RIDE, now);
  if (!startPerformanceSample(error)) {
    performanceSampleActive = false;
    performanceSampleReady = true;
    performanceSamplePassed = false;
    performanceSampleError = error != NULL ? error : "DISPLAY_INIT";
    session->pause(millis());
    changeView(BENCHMARK_RESULT, millis());
  }
  return true;
}

bool GravityDefiedApp::startSelected(uint32_t now)
{
  leaveTestLevel();
  if (session == NULL || !session->isReady() ||
      selectedSet < 0 || selectedSet >= SET_COUNT ||
      selectedLeague < 0 || selectedLeague >= LEAGUE_COUNT ||
      selectedLeague > maxUnlockedLeague || selectedTrack < 0 ||
      selectedTrack >= session->levelCount(selectedSet) ||
      selectedTrack > maxUnlockedTrack[selectedSet]) {
    return false;
  }
  session->setSettings(gameSettings);
  if (!session->startLevel(selectedSet, selectedTrack, selectedLeague, now)) {
    return false;
  }
  testLevelActive = false;
  selectedTrackBySet[selectedSet] = selectedTrack;
  finishHandled = false;
  finishTimeMs = 0;
  finishRank = -1;
  finishUnlockedTrack = false;
  finishUnlockedLeague = false;
  resultChoice = 0;
  scoreLeague = selectedLeague;
  progressDirty = true;
  bool saved = saveProgress();
  changeView(RIDE, now);
  if (!saved) {
    session->pause(now);
    showNotice(SAVE_FAILED, RIDE, now);
  }
  return true;
}

bool GravityDefiedApp::markFinished()
{
  if (finishHandled) {
    if (testLevelActive) {
      return true;
    }
    bool recordsSaved = saveRecords();
    bool progressSaved = saveProgress();
    return recordsSaved && progressSaved;
  }
  if (session == NULL || selectedSet < 0 || selectedSet >= SET_COUNT) {
    return false;
  }
  int count = session->levelCount(selectedSet);
  if (selectedTrack < 0 || selectedTrack >= count) {
    return false;
  }
  if (testLevelActive) {
    finishHandled = true;
    finishTimeMs = session->getElapsedMs();
    finishRank = -1;
    finishUnlockedTrack = false;
    finishUnlockedLeague = false;
    return true;
  }

  finishHandled = true;
  finishTimeMs = session->getElapsedMs();
  int previousOpenTrack = maxUnlockedTrack[selectedSet];
  int previousOpenLeague = maxUnlockedLeague;
  bool newlyCompleted = selectedTrack < 16 &&
      !(completedMask[selectedSet] & (1u << selectedTrack));
  if (selectedTrack < 16) {
    completedMask[selectedSet] |= static_cast<uint16_t>(1u << selectedTrack);
  }
  finishRank = insertRecord(selectedLeague, selectedSet, selectedTrack,
                            finishTimeMs, initials);
  if (selectedTrack + 1 < count &&
      maxUnlockedTrack[selectedSet] < selectedTrack + 1) {
    maxUnlockedTrack[selectedSet] = selectedTrack + 1;
  }
  if (selectedTrack + 1 == count && selectedSet + 1 < SET_COUNT &&
      maxUnlockedTrack[selectedSet + 1] < 0) {
    maxUnlockedTrack[selectedSet + 1] = 0;
  }
  if (newlyCompleted && selectedTrack + 1 == count) {
    int unlockedLeague = selectedSet + 1;
    if (unlockedLeague >= LEAGUE_COUNT) {
      unlockedLeague = LEAGUE_COUNT - 1;
    }
    if (maxUnlockedLeague < unlockedLeague) {
      maxUnlockedLeague = unlockedLeague;
    }
  }
  finishUnlockedTrack = maxUnlockedTrack[selectedSet] > previousOpenTrack;
  finishUnlockedLeague = maxUnlockedLeague > previousOpenLeague;
  progressDirty = true;
  bool recordsSaved = saveRecords();
  bool progressSaved = saveProgress();
  return recordsSaved && progressSaved;
}

void GravityDefiedApp::startNextOrSelect(uint32_t now)
{
  int count = session == NULL ? 0 : session->levelCount(selectedSet);
#ifdef WIPHONE_TEST_HARNESS
  if (testLevelActive) {
    int nextTrack = selectedTrack + 1;
    if (nextTrack < count &&
        startLevelForTest(selectedSet, nextTrack, selectedLeague, now)) {
      return;
    }
    leaveTestLevel();
    changeView(LEVEL_SELECT, now);
    return;
  }
#endif
  if (selectedTrack + 1 < count &&
      selectedTrack + 1 <= maxUnlockedTrack[selectedSet]) {
    ++selectedTrack;
    selectedTrackBySet[selectedSet] = selectedTrack;
    progressDirty = true;
    if (startSelected(now)) {
      return;
    }
  }
  changeView(LEVEL_SELECT, now);
}

void GravityDefiedApp::openFinishScreen(uint32_t now)
{
  bool rankedRecordExists = finishRank >= 0 && finishRank < 3 &&
      selectedLeague >= 0 && selectedLeague < LEAGUE_COUNT &&
      selectedSet >= 0 && selectedSet < SET_COUNT &&
      selectedTrack >= 0 && selectedTrack < MAX_TRACKS &&
      records[selectedLeague][selectedSet][selectedTrack][finishRank].elapsedMs ==
          finishTimeMs;
  if (!rankedRecordExists) {
    finishRank = -1;
  }
  nameCursor = 0;
  resultChoice = 0;
  changeView(finishRank >= 0 ? NAME_ENTRY : FINISH_RESULT, now);
}

void GravityDefiedApp::onSuspend(uint32_t now)
{
  if (view == RIDE && session != NULL) {
    if (menuBenchmarkActive) {
      failPerformanceSample("SUSPENDED");
      session->pause(now);
      changeView(BENCHMARK_RESULT, now);
      return;
    }
    bool saved = true;
    if (session->getState() == GravitySession::FINISHING ||
        session->getState() == GravitySession::FINISHED) {
      saved = markFinished();
    }
    session->pause(now);
    pauseChoice = 0;
    changeView(PAUSE_MENU, now);
    if (!saved) {
      showNotice(SAVE_FAILED, PAUSE_MENU, now);
    }
  }
}

appEventResult GravityDefiedApp::processRideEvent(EventType event,
                                                   uint32_t now)
{
  if (session == NULL) {
    changeView(MAIN_MENU, now);
    return REDRAW_SCREEN;
  }

  if (event == APP_TIMER_EVENT && pipelineActive) {
    const char* error = NULL;
    if (!pollRideCompletion(error)) {
      failPerformanceSample(error);
      return DO_NOTHING;
    }
  }
  if (menuBenchmarkActive && performanceSampleReady) {
    session->pause(now);
    changeView(BENCHMARK_RESULT, now);
    return REDRAW_SCREEN;
  }

  GravitySession::State state = session->getState();
  if (state == GravitySession::FINISHED && menuBenchmarkActive) {
    session->restart(now);
    finishHandled = false;
    return REDRAW_SCREEN;
  }
  if (state == GravitySession::FINISHED) {
    bool saved = markFinished();
    openFinishScreen(now);
    if (!saved) {
      View returnView = view;
      showNotice(SAVE_FAILED, returnView, now);
    }
    return REDRAW_SCREEN;
  }
  if (LOGIC_BUTTON_BACK(event) && menuBenchmarkActive) {
    failPerformanceSample("USER_ABORT");
    session->pause(now);
    changeView(BENCHMARK_RESULT, now);
    return REDRAW_SCREEN;
  }
  if (LOGIC_BUTTON_BACK(event)) {
    bool saved = true;
    if (state == GravitySession::FINISHING || state == GravitySession::FINISHED) {
      saved = markFinished();
    }
    session->pause(now);
    pauseChoice = 0;
    changeView(PAUSE_MENU, now);
    if (!saved) {
      showNotice(SAVE_FAILED, PAUSE_MENU, now);
    }
    return REDRAW_SCREEN;
  }
  if (LOGIC_BUTTON_OK(event)) {
    if (state == GravitySession::CRASHED) {
      session->restart(now);
      finishHandled = false;
      return REDRAW_SCREEN;
    }
    if (state == GravitySession::ERROR) {
      if (menuBenchmarkActive) {
        failPerformanceSample("GAME_ERROR");
        session->pause(now);
        changeView(BENCHMARK_RESULT, now);
      } else {
        leaveTestLevel();
        showNotice(GAME_DATA_ERROR, LEVEL_SELECT, now);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  uint32_t pressedKey = rideKeyMask(event);
  if (pressedKey != 0) {
    session->pressKey(pressedKey, now);
    return DO_NOTHING;
  }
  if (event != APP_TIMER_EVENT) {
    return DO_NOTHING;
  }

  uint32_t heldKeys = menuBenchmarkActive
      ? WIPHONE_KEY_MASK_UP : wiPhoneHeldKeys();
  bool redraw = session->update(now, heldKeys);
  GravitySession::State updatedState = session->getState();
  if (updatedState == GravitySession::ERROR && menuBenchmarkActive) {
    failPerformanceSample("GAME_ERROR");
    session->pause(now);
    changeView(BENCHMARK_RESULT, now);
    return REDRAW_SCREEN;
  }
  if ((updatedState == GravitySession::FINISHING ||
       updatedState == GravitySession::FINISHED) && !finishHandled) {
    if (!markFinished()) {
      session->pause(now);
      showNotice(SAVE_FAILED, RIDE, now);
      return REDRAW_SCREEN;
    }
    redraw = true;
  }
  if (updatedState == GravitySession::FINISHED && !menuBenchmarkActive) {
    openFinishScreen(now);
    redraw = true;
  }
  return redraw ? REDRAW_SCREEN : DO_NOTHING;
}

appEventResult GravityDefiedApp::processMenuEvent(EventType event,
                                                   uint32_t now)
{
  event = menuNavigationEvent(event);

  if (view == MAIN_MENU) {
    if (LOGIC_BUTTON_BACK(event)) {
      return EXIT_APP;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      mainChoice = movedChoice(mainChoice, 6, event);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event) || event == WIPHONE_KEY_RIGHT) {
      if (mainChoice == 0) {
        if (session != NULL && session->isReady()) {
          changeView(LEVEL_SELECT, now);
        } else {
          showNotice(GAME_DATA_ERROR, MAIN_MENU, now);
        }
      } else if (mainChoice == 1) {
        const char* error = NULL;
        if (!startMenuBenchmark(now, error)) {
          showNotice(GAME_DATA_ERROR, MAIN_MENU, now);
        }
      } else if (mainChoice == 2) {
        openOptions(MAIN_MENU, now);
      } else if (mainChoice == 3) {
        openHelp(MAIN_MENU, now);
      } else if (mainChoice == 4) {
        changeView(ABOUT, now);
      } else {
        return EXIT_APP;
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == BENCHMARK_RESULT) {
    if (LOGIC_BUTTON_BACK(event) || LOGIC_BUTTON_OK(event) ||
        event == WIPHONE_KEY_RIGHT) {
      menuBenchmarkActive = false;
      clearPerformanceSample();
      leaveTestLevel();
      mainChoice = 1;
      changeView(MAIN_MENU, now);
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == LEVEL_SELECT) {
    if (LOGIC_BUTTON_BACK(event)) {
      mainChoice = 0;
      changeView(MAIN_MENU, now);
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_LEFT || event == WIPHONE_KEY_RIGHT) {
      selectedTrackBySet[selectedSet] = selectedTrack;
      int direction = event == WIPHONE_KEY_RIGHT ? 1 : -1;
      selectedSet = (selectedSet + direction + SET_COUNT) % SET_COUNT;
      selectedTrack = selectedTrackBySet[selectedSet];
      int count = session == NULL ? 0 : session->levelCount(selectedSet);
      if (selectedTrack >= count) {
        selectedTrack = count > 0 ? count - 1 : 0;
      }
      progressDirty = true;
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      int count = session == NULL ? 0 : session->levelCount(selectedSet);
      if (count > 0) {
        selectedTrack = movedChoice(selectedTrack, count, event);
        selectedTrackBySet[selectedSet] = selectedTrack;
        progressDirty = true;
      }
      return REDRAW_SCREEN;
    }
    if (event == '1' || event == '3') {
      int direction = event == '3' ? 1 : -1;
      selectedLeague =
          (selectedLeague + direction + LEAGUE_COUNT) % LEAGUE_COUNT;
      progressDirty = true;
      return REDRAW_SCREEN;
    }
    if (event == '#') {
      scoreLeague = selectedLeague <= maxUnlockedLeague
          ? selectedLeague : maxUnlockedLeague;
      changeView(HIGHSCORE, now);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event)) {
      if (startSelected(now)) {
        return REDRAW_SCREEN;
      }
      NoticeType type = session == NULL || !session->isReady()
          ? GAME_DATA_ERROR : LOCKED_SELECTION;
      showNotice(type, LEVEL_SELECT, now);
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == PAUSE_MENU) {
    if (LOGIC_BUTTON_BACK(event)) {
      resumeRide(now);
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      pauseChoice = movedChoice(pauseChoice, 5, event);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event) || event == WIPHONE_KEY_RIGHT) {
      if (pauseChoice == 0) {
        resumeRide(now);
      } else if (pauseChoice == 1) {
        if (session != NULL) {
          session->restart(now);
        }
        finishHandled = false;
        changeView(RIDE, now);
      } else if (pauseChoice == 2) {
        openOptions(PAUSE_MENU, now);
      } else if (pauseChoice == 3) {
        openHelp(PAUSE_MENU, now);
      } else {
        leaveTestLevel();
        changeView(LEVEL_SELECT, now);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == OPTIONS) {
    if (LOGIC_BUTTON_BACK(event)) {
      changeView(optionsReturn, now);
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      optionsChoice = movedChoice(optionsChoice, 9, event);
      return REDRAW_SCREEN;
    }
    if (event != WIPHONE_KEY_LEFT && event != WIPHONE_KEY_RIGHT &&
        !LOGIC_BUTTON_OK(event)) {
      return DO_NOTHING;
    }
    if (optionsChoice == 7) {
      if (event != WIPHONE_KEY_LEFT) {
        pendingAction = CLEAR_RECORDS;
        confirmChoice = 0;
        changeView(CONFIRM, now);
        return REDRAW_SCREEN;
      }
      return DO_NOTHING;
    }
    if (optionsChoice == 8) {
      if (event != WIPHONE_KEY_LEFT) {
        changeView(optionsReturn, now);
        return REDRAW_SCREEN;
      }
      return DO_NOTHING;
    }

    if (optionsChoice == 4) {
      int keyset = static_cast<int>(gameSettings.keyset);
      int direction = event == WIPHONE_KEY_LEFT ? -1 : 1;
      keyset = (keyset + direction + 3) % 3;
      gameSettings.keyset = static_cast<GravitySession::Keyset>(keyset);
    } else {
      bool* setting = optionsChoice == 0 ? &gameSettings.perspective :
                      (optionsChoice == 1 ? &gameSettings.shadows :
                       (optionsChoice == 2 ? &gameSettings.driverSprite :
                        (optionsChoice == 3 ? &gameSettings.bikeSprite :
                         (optionsChoice == 5 ? &gameSettings.lookAhead :
                          &showFpsCounter))));
      *setting = LOGIC_BUTTON_OK(event) ? !*setting
          : event == WIPHONE_KEY_RIGHT;
    }
    if (session != NULL) {
      session->setSettings(gameSettings);
    }
    configDirty = true;
    if (!saveConfig()) {
      showNotice(SAVE_FAILED, OPTIONS, now);
    }
    return REDRAW_SCREEN;
  }

  if (view == HELP) {
    if (LOGIC_BUTTON_BACK(event)) {
      changeView(helpReturn, now);
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      helpChoice = movedChoice(helpChoice, 6, event);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event) || event == WIPHONE_KEY_RIGHT) {
      if (helpChoice == 5) {
        changeView(helpReturn, now);
      } else {
        helpPage = helpChoice;
        changeView(HELP_PAGE, now);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == HELP_PAGE) {
    if (LOGIC_BUTTON_BACK(event) || LOGIC_BUTTON_OK(event)) {
      changeView(HELP, now);
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == ABOUT) {
    if (LOGIC_BUTTON_BACK(event) || LOGIC_BUTTON_OK(event)) {
      changeView(MAIN_MENU, now);
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == CONFIRM) {
    int count = pendingAction == CLEAR_RECORDS ? 3 : 2;
    if (LOGIC_BUTTON_BACK(event)) {
      if (pendingAction == FULL_RESET) {
        pendingAction = CLEAR_RECORDS;
        confirmChoice = 0;
      } else {
        changeView(OPTIONS, now);
      }
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      confirmChoice = movedChoice(confirmChoice, count, event);
      return REDRAW_SCREEN;
    }
    if (!LOGIC_BUTTON_OK(event) && event != WIPHONE_KEY_RIGHT) {
      return DO_NOTHING;
    }
    if (pendingAction == CLEAR_RECORDS) {
      if (confirmChoice == 0) {
        changeView(OPTIONS, now);
      } else if (confirmChoice == 1) {
        if (clearRecords()) {
          showNotice(RECORDS_CLEARED, OPTIONS, now);
        } else {
          showNotice(SAVE_FAILED, CONFIRM, now);
        }
      } else {
        pendingAction = FULL_RESET;
        confirmChoice = 0;
      }
      return REDRAW_SCREEN;
    }
    if (confirmChoice == 0) {
      pendingAction = CLEAR_RECORDS;
      confirmChoice = 0;
      return REDRAW_SCREEN;
    }
    if (fullReset()) {
      return EXIT_APP;
    }
    showNotice(SAVE_FAILED, CONFIRM, now);
    return REDRAW_SCREEN;
  }

  if (view == NOTICE) {
    if (LOGIC_BUTTON_BACK(event) || LOGIC_BUTTON_OK(event)) {
      if (noticeReturn == RIDE) {
        resumeRide(now);
      } else {
        changeView(noticeReturn, now);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == NAME_ENTRY) {
    if (event == WIPHONE_KEY_LEFT || event == WIPHONE_KEY_RIGHT) {
      int direction = event == WIPHONE_KEY_RIGHT ? 1 : -1;
      nameCursor = (nameCursor + direction + 3) % 3;
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      int value = initials[nameCursor] == ' '
          ? 26 : initials[nameCursor] - 'A';
      int direction = event == WIPHONE_KEY_DOWN ? 1 : -1;
      value = (value + direction + 27) % 27;
      initials[nameCursor] = value == 26 ? ' ' : static_cast<char>('A' + value);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event) || LOGIC_BUTTON_BACK(event)) {
      if (!updateFinishRecordName()) {
        showNotice(SAVE_FAILED, NAME_ENTRY, now);
        return REDRAW_SCREEN;
      }
      changeView(FINISH_RESULT, now);
      resultChoice = 0;
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == FINISH_RESULT) {
    int count = session == NULL ? 0 : session->levelCount(selectedSet);
    bool hasNext = selectedTrack + 1 < count;
    int optionCount = hasNext ? 3 : 2;
    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      resultChoice = movedChoice(resultChoice, optionCount, event);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_BACK(event)) {
      leaveTestLevel();
      changeView(LEVEL_SELECT, now);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(event)) {
      int action = hasNext ? resultChoice : resultChoice + 1;
      if (action == 0) {
        startNextOrSelect(now);
      } else if (action == 1) {
#ifdef WIPHONE_TEST_HARNESS
        if (testLevelActive) {
          startLevelForTest(selectedSet, selectedTrack, selectedLeague, now);
        } else
#endif
        {
          startSelected(now);
        }
      } else {
        leaveTestLevel();
        changeView(LEVEL_SELECT, now);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == HIGHSCORE) {
    if (LOGIC_BUTTON_BACK(event) || LOGIC_BUTTON_OK(event)) {
      changeView(LEVEL_SELECT, now);
      return REDRAW_SCREEN;
    }
    if (event == WIPHONE_KEY_LEFT || event == WIPHONE_KEY_RIGHT) {
      int leagueCount = maxUnlockedLeague + 1;
      if (leagueCount < 1) {
        leagueCount = 1;
      }
      int direction = event == WIPHONE_KEY_RIGHT ? 1 : -1;
      scoreLeague = (scoreLeague + direction + leagueCount) % leagueCount;
      return REDRAW_SCREEN;
    }
  }
  return DO_NOTHING;
}

appEventResult GravityDefiedApp::processEvent(EventType event)
{
  uint32_t now = millis();
  displayPipeline.serviceSdRestore(now);
  if (event == SCREEN_SLEEP_EVENT) {
    onSuspend(now);
    return DO_NOTHING;
  }
  if (pipelineCleanupPending) {
    const char* error = NULL;
    if (!releaseRidePipeline(error)) {
      pipelineError = error;
      return DO_NOTHING;
    }
    controlState.msAppTimerEventPeriod =
        view == RIDE ? RIDE_TIMER_PERIOD_MS : 0;
    controlState.msAppTimerEventLast = now;
    return REDRAW_SCREEN;
  }
  return view == RIDE
      ? processRideEvent(event, now)
      : processMenuEvent(event, now);
}

void GravityDefiedApp::drawMenu(const char* title, const char* const* labels,
                                int count, int selected, int top, int spacing)
{
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(title, lcd.width() / 2, 10, 4);
  for (int i = 0; i < count; ++i) {
    lcd.setTextColor(i == selected ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[i], lcd.width() / 2, top + i * spacing, 2);
  }
}

void GravityDefiedApp::redrawMainMenu()
{
  lcd.fillScreen(TFT_WHITE);
  gravityDrawImage(lcd, gravitySplashImage,
                   (lcd.width() - gravitySplashImage.width) / 2, 12);
  const char* labels[] = {
    "Play Menu >", "Benchmark >", "Options >",
    "Help >", "About >", "Exit Game"
  };
  lcd.setTextDatum(TC_DATUM);
  for (int i = 0; i < 6; ++i) {
    lcd.setTextColor(i == mainChoice ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[i], lcd.width() / 2, 82 + i * 34, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("OK/5: select  Back/0: exit", lcd.width() / 2, 292, 1);
}

void GravityDefiedApp::redrawLevelSelect()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.drawString("Play", lcd.width() / 2, 7, 4);

  lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
  lcd.drawString(SET_NAMES[selectedSet], lcd.width() / 2, 43, 4);

  char leagueText[24];
  snprintf(leagueText, sizeof(leagueText), "League: %s",
           LEAGUE_NAMES[selectedLeague]);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(leagueText, lcd.width() / 2, 82, 2);

  int count = session == NULL ? 0 : session->levelCount(selectedSet);
  char position[24];
  snprintf(position, sizeof(position), "Track %d/%d",
           count > 0 ? selectedTrack + 1 : 0, count);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString(position, lcd.width() / 2, 109, 2);

  const char* name = count > 0
      ? session->levelName(selectedSet, selectedTrack) : "level data error";
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(name, lcd.width() / 2, 137, 2);

  bool trackUnlocked = count > 0 &&
                       selectedTrack <= maxUnlockedTrack[selectedSet];
  bool leagueUnlocked = selectedLeague <= maxUnlockedLeague;
  bool unlocked = trackUnlocked && leagueUnlocked;
  bool completed = selectedTrack < 16 &&
      (completedMask[selectedSet] & (1u << selectedTrack));
  const char* status = !trackUnlocked ? "TRACK LOCKED" :
                       (!leagueUnlocked ? "LEAGUE LOCKED" :
                        (completed ? "Completed" : "Unlocked"));
  lcd.setTextColor(unlocked ? TFT_DARKGREEN : TFT_RED, TFT_WHITE);
  lcd.drawString(status, lcd.width() / 2, 166, 2);

  char bestText[28];
  uint32_t best = selectedTrack < MAX_TRACKS
      ? records[selectedLeague][selectedSet][selectedTrack][0].elapsedMs : 0;
  if (best > 0) {
    char timeText[20];
    formatTime(best, timeText, sizeof(timeText));
    snprintf(bestText, sizeof(bestText), "Best: %s", timeText);
  } else {
    snprintf(bestText, sizeof(bestText), "Best: --");
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString(bestText, lcd.width() / 2, 195, 2);
  lcd.drawString("Left/Right or 4/6: level", lcd.width() / 2, 220, 1);
  lcd.drawString("Up/Down or 2/8: track", lcd.width() / 2, 241, 1);
  lcd.drawString("1/3: league  #: score", lcd.width() / 2, 262, 1);
  lcd.drawString("OK/5: start  Back/0: Main", lcd.width() / 2, 284, 1);
}

void GravityDefiedApp::drawRasterOverlay()
{
  for (int y = 0; y < lcd.height(); y += gravityRasterImage.height) {
    for (int x = 0; x < lcd.width(); x += gravityRasterImage.width) {
      gravityDrawImage(lcd, gravityRasterImage, x, y);
    }
  }
}

void GravityDefiedApp::redrawPauseMenu()
{
  if (session != NULL) {
    session->render(millis());
  } else {
    lcd.fillScreen(TFT_WHITE);
  }
  drawRasterOverlay();
  lcd.fillRect(22, 23, lcd.width() - 44, lcd.height() - 46, TFT_WHITE);
  lcd.drawRect(22, 23, lcd.width() - 44, lcd.height() - 46, TFT_DARKGREY);
  char restart[40];
  snprintf(restart, sizeof(restart), "Restart: %s",
           session == NULL ? "---" : session->levelName(selectedSet, selectedTrack));
  const char* labels[] = {
    "Continue", restart, "Options >", "Help >", "Play Menu"
  };
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString("Ingame", lcd.width() / 2, 35, 4);
  for (int i = 0; i < 5; ++i) {
    lcd.setTextColor(i == pauseChoice ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[i], lcd.width() / 2, 82 + i * 38, 2);
  }
  lcd.fillRect(0, 278, lcd.width(), lcd.height() - 278, TFT_WHITE);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("Back/0: Continue", lcd.width() / 2, 285, 1);
}

void GravityDefiedApp::redrawOptions()
{
  lcd.fillScreen(TFT_WHITE);
  char rows[9][36];
  snprintf(rows[0], sizeof(rows[0]), "Perspective: %s",
           gameSettings.perspective ? "On" : "Off");
  snprintf(rows[1], sizeof(rows[1]), "Shadows: %s",
           gameSettings.shadows ? "On" : "Off");
  snprintf(rows[2], sizeof(rows[2]), "Driver sprite: %s",
           gameSettings.driverSprite ? "On" : "Off");
  snprintf(rows[3], sizeof(rows[3]), "Bike sprite: %s",
           gameSettings.bikeSprite ? "On" : "Off");
  snprintf(rows[4], sizeof(rows[4]), "Input: Keyset %d",
           static_cast<int>(gameSettings.keyset) + 1);
  snprintf(rows[5], sizeof(rows[5]), "Look ahead: %s",
           gameSettings.lookAhead ? "On" : "Off");
  snprintf(rows[6], sizeof(rows[6]), "FPS counter: %s",
           showFpsCounter ? "On" : "Off");
  snprintf(rows[7], sizeof(rows[7]), "Clear highscore >");
  snprintf(rows[8], sizeof(rows[8]), "Back");
  const char* labels[] = {
    rows[0], rows[1], rows[2], rows[3], rows[4],
    rows[5], rows[6], rows[7], rows[8]
  };
  drawMenu("Options", labels, 9, optionsChoice, 45, 27);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("4/6: change  5: select", lcd.width() / 2, 286, 1);
}

void GravityDefiedApp::redrawHelp()
{
  lcd.fillScreen(TFT_WHITE);
  const char* labels[] = {
    "Objective >", "Keys >", "Unlocking >",
    "Highscore >", "Options >", "Back"
  };
  drawMenu("Help", labels, 6, helpChoice, 62, 38);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("OK/5: open  Back/0: return", lcd.width() / 2, 291, 1);
}

void GravityDefiedApp::redrawHelpPage()
{
  static const char* const TITLES[] = {
    "Objective", "Keys", "Unlocking", "Highscore", "Options"
  };
  static const char* const OBJECTIVE[] = {
    "Reach the finish quickly.", "Land on both wheels.",
    "Use lean while airborne.", "Gas drives; brake slows.",
    "A crash restarts the track."
  };
  static const char* const KEYS[] = {
    "Menus: 2/8 move", "4/6 change, 5 selects",
    "0 goes back", "Ride D-pad: gas/brake",
    "and left/right lean", "Options has 3 keysets"
  };
  static const char* const UNLOCKING[] = {
    "Finish tracks to unlock", "the next track.",
    "Complete Easy for 175cc,", "Medium for 220cc, and",
    "Pro for the 325cc league."
  };
  static const char* const HIGHSCORE_HELP[] = {
    "Each track and league", "stores the best 3 times.",
    "Qualify to enter a", "three-letter name.",
    "Browse leagues with", "Left and Right."
  };
  static const char* const OPTIONS_HELP[] = {
    "Perspective and shadows", "change track rendering.",
    "Sprites switch bike and", "driver artwork.",
    "Look ahead moves camera.", "Input selects a keyset."
  };
  const char* const* lines = OBJECTIVE;
  int count = 5;
  if (helpPage == 1) {
    lines = KEYS;
    count = 6;
  } else if (helpPage == 2) {
    lines = UNLOCKING;
  } else if (helpPage == 3) {
    lines = HIGHSCORE_HELP;
    count = 6;
  } else if (helpPage == 4) {
    lines = OPTIONS_HELP;
    count = 6;
  }

  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(TITLES[helpPage], lcd.width() / 2, 12, 4);
  for (int i = 0; i < count; ++i) {
    lcd.drawString(lines[i], lcd.width() / 2, 72 + i * 29, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("OK/5 or Back/0: Help", lcd.width() / 2, 290, 1);
}

void GravityDefiedApp::redrawAbout()
{
  lcd.fillScreen(TFT_WHITE);
  gravityDrawImage(lcd, gravityLogoImage,
                   (lcd.width() - gravityLogoImage.width) / 2, 15);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString("Gravity Defied", lcd.width() / 2, 78, 4);
  lcd.drawString("Trial Racing v1.0", lcd.width() / 2, 116, 2);
  lcd.drawString("by Codebrew Software", lcd.width() / 2, 148, 2);
  lcd.drawString("(c) 2004", lcd.width() / 2, 174, 2);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("brought 2 you by pascha", lcd.width() / 2, 210, 2);
  lcd.drawString("www.codebrew.se", lcd.width() / 2, 239, 2);
  lcd.drawString("OK/5 or Back/0: Main", lcd.width() / 2, 286, 1);
}

void GravityDefiedApp::redrawConfirm()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_RED, TFT_WHITE);
  lcd.drawString(pendingAction == CLEAR_RECORDS
                     ? "Clear highscore?" : "Full reset?",
                 lcd.width() / 2, 22, 4);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  if (pendingAction == CLEAR_RECORDS) {
    lcd.drawString("Delete all saved times", lcd.width() / 2, 78, 2);
    lcd.drawString("for every track/league?", lcd.width() / 2, 104, 2);
    const char* labels[] = { "No", "Yes", "Full Reset >" };
    for (int i = 0; i < 3; ++i) {
      lcd.setTextColor(i == confirmChoice ? TFT_DARKGREEN : TFT_BLACK,
                       TFT_WHITE);
      lcd.drawString(labels[i], lcd.width() / 2, 166 + i * 36, 2);
    }
  } else {
    lcd.drawString("Reset progress, options,", lcd.width() / 2, 78, 2);
    lcd.drawString("name and all highscores?", lcd.width() / 2, 104, 2);
    lcd.drawString("The game will close.", lcd.width() / 2, 131, 2);
    const char* labels[] = { "No", "Yes" };
    for (int i = 0; i < 2; ++i) {
      lcd.setTextColor(i == confirmChoice ? TFT_DARKGREEN : TFT_BLACK,
                       TFT_WHITE);
      lcd.drawString(labels[i], lcd.width() / 2, 192 + i * 39, 2);
    }
  }
}

void GravityDefiedApp::redrawNotice()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(noticeType == RECORDS_CLEARED ? TFT_DARKGREEN : TFT_RED,
                   TFT_WHITE);
  lcd.drawString(noticeType == RECORDS_CLEARED ? "Done" :
                 (noticeType == SAVE_FAILED ? "Save failed" : "GDTR"),
                 lcd.width() / 2, 40, 4);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  if (noticeType == RECORDS_CLEARED) {
    lcd.drawString("Highscores have been", lcd.width() / 2, 115, 2);
    lcd.drawString("cleared.", lcd.width() / 2, 142, 2);
  } else if (noticeType == SAVE_FAILED) {
    lcd.drawString("Could not save game data.", lcd.width() / 2, 115, 2);
    lcd.drawString("Check storage and retry.", lcd.width() / 2, 142, 2);
  } else if (noticeType == GAME_DATA_ERROR) {
    lcd.drawString("Game data is unavailable.", lcd.width() / 2, 126, 2);
  } else {
    lcd.drawString("Complete more tracks to", lcd.width() / 2, 108, 2);
    lcd.drawString("unlock this track/league", lcd.width() / 2, 135, 2);
    lcd.drawString("combination.", lcd.width() / 2, 162, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("OK/5 or Back/0: return", lcd.width() / 2, 282, 1);
}

void GravityDefiedApp::redrawBenchmarkResult()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(performanceSamplePassed ? TFT_DARKGREEN : TFT_RED,
                   TFT_WHITE);
  lcd.drawString(performanceSamplePassed ? "20 FPS PASS" : "Benchmark FAIL",
                 lcd.width() / 2, 18, 4);

  uint32_t wallUs = performanceFirstCompletionAt == 0
      ? 0 : performanceLastCompletionAt - performanceFirstCompletionAt;
  uint32_t fpsMilli = wallUs == 0 ? 0 : static_cast<uint32_t>(
      static_cast<uint64_t>(performanceIntervals) * 1000000000ULL / wallUs);
  char row[40];
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  snprintf(row, sizeof(row), "Completed FPS: %u.%03u",
           static_cast<unsigned>(fpsMilli / 1000),
           static_cast<unsigned>(fpsMilli % 1000));
  lcd.drawString(row, lcd.width() / 2, 76, 2);
  snprintf(row, sizeof(row), "LCD: %u frames",
           static_cast<unsigned>(performanceLcd.count));
  lcd.drawString(row, lcd.width() / 2, 108, 2);
  snprintf(row, sizeof(row), "LCD avg: %u.%03u ms",
           static_cast<unsigned>(performanceLcd.count == 0 ? 0 :
               performanceLcd.sumUs / performanceLcd.count / 1000),
           static_cast<unsigned>(performanceLcd.count == 0 ? 0 :
               (performanceLcd.sumUs / performanceLcd.count) % 1000));
  lcd.drawString(row, lcd.width() / 2, 140, 2);
  snprintf(row, sizeof(row), "Render avg: %u.%03u ms",
           static_cast<unsigned>(performanceRender.count == 0 ? 0 :
               performanceRender.sumUs / performanceRender.count / 1000),
           static_cast<unsigned>(performanceRender.count == 0 ? 0 :
               (performanceRender.sumUs / performanceRender.count) % 1000));
  lcd.drawString(row, lcd.width() / 2, 172, 2);
  snprintf(row, sizeof(row), "Late frames: %u",
           static_cast<unsigned>(performanceLateCount));
  lcd.drawString(row, lcd.width() / 2, 204, 2);
  lcd.setTextColor(performanceSamplePassed ? TFT_DARKGREY : TFT_RED,
                   TFT_WHITE);
  lcd.drawString(performanceSampleError, lcd.width() / 2, 239, 2);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("OK/5 or Back/0: return", lcd.width() / 2, 286, 1);
}

void GravityDefiedApp::redrawNameEntry()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
  char placeText[24];
  snprintf(placeText, sizeof(placeText), "%d%s place",
           finishRank + 1,
           finishRank == 0 ? "st" : (finishRank == 1 ? "nd" : "rd"));
  lcd.drawString(placeText, lcd.width() / 2, 22, 4);

  char timeText[20];
  formatTime(finishTimeMs, timeText, sizeof(timeText));
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(timeText, lcd.width() / 2, 72, 4);
  lcd.drawString("Enter name", lcd.width() / 2, 120, 2);

  for (int i = 0; i < 3; ++i) {
    char letter[2] = { initials[i], '\0' };
    lcd.setTextColor(i == nameCursor ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(letter, lcd.width() / 2 - 52 + i * 52, 158, 4);
    if (i == nameCursor) {
      lcd.fillRect(lcd.width() / 2 - 65 + i * 52, 190, 27, 3,
                   TFT_DARKGREEN);
    }
  }

  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("Left/Right or 4/6: position", lcd.width() / 2, 236, 1);
  lcd.drawString("Up/Down or 2/8: character", lcd.width() / 2, 257, 1);
  lcd.drawString("OK/5: save", lcd.width() / 2, 284, 1);
}

void GravityDefiedApp::redrawFinishResult()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
  lcd.drawString("Finished", lcd.width() / 2, 12, 4);

  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(session == NULL ? "---" :
                 session->levelName(selectedSet, selectedTrack),
                 lcd.width() / 2, 55, 2);
  char timeText[20];
  formatTime(finishTimeMs, timeText, sizeof(timeText));
  lcd.drawString(timeText, lcd.width() / 2, 82, 4);

  char detail[44];
  if (finishRank >= 0) {
    snprintf(detail, sizeof(detail), "Highscore: place %d", finishRank + 1);
  } else {
    snprintf(detail, sizeof(detail), "No highscore");
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString(detail, lcd.width() / 2, 125, 2);

  int completed = 0;
  uint16_t mask = completedMask[selectedSet];
  while (mask) {
    completed += mask & 1u;
    mask >>= 1;
  }
  int trackCount = session == NULL ? 0 : session->levelCount(selectedSet);
  snprintf(detail, sizeof(detail), "Completed: %d/%d", completed, trackCount);
  lcd.drawString(detail, lcd.width() / 2, 151, 2);

  if (finishUnlockedLeague) {
    snprintf(detail, sizeof(detail), "%s league unlocked",
             LEAGUE_NAMES[maxUnlockedLeague]);
    lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
    lcd.drawString(detail, lcd.width() / 2, 178, 2);
  } else if (finishUnlockedTrack) {
    lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
    lcd.drawString("Next track unlocked", lcd.width() / 2, 178, 2);
  }

  bool hasNext = selectedTrack + 1 < trackCount;
  const char* labels[3];
  int optionCount = 0;
  if (hasNext) {
    labels[optionCount++] = "Next";
  }
  labels[optionCount++] = "Restart";
  labels[optionCount++] = "Play Menu";
  for (int i = 0; i < optionCount; ++i) {
    lcd.setTextColor(i == resultChoice ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[i], lcd.width() / 2, 218 + i * 27, 2);
  }
}

void GravityDefiedApp::redrawHighscores()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString("Highscore", lcd.width() / 2, 10, 4);
  lcd.drawString(session == NULL ? "---" :
                 session->levelName(selectedSet, selectedTrack),
                 lcd.width() / 2, 53, 2);
  lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
  lcd.drawString(LEAGUE_NAMES[scoreLeague], lcd.width() / 2, 80, 2);

  char row[40];
  for (int rank = 0; rank < 3; ++rank) {
    const Record& record = records[scoreLeague][selectedSet][selectedTrack][rank];
    if (record.elapsedMs > 0) {
      char timeText[20];
      formatTime(record.elapsedMs, timeText, sizeof(timeText));
      snprintf(row, sizeof(row), "%d. %s  %s",
               rank + 1, record.name, timeText);
    } else {
      snprintf(row, sizeof(row), "%d. ---  --:--.--", rank + 1);
    }
    lcd.setTextColor(rank == 0 ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(row, lcd.width() / 2, 123 + rank * 38, 2);
  }

  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("Left/Right or 4/6: league", lcd.width() / 2, 257, 1);
  lcd.drawString("OK/5 or Back/0: return", lcd.width() / 2, 284, 1);
}

void GravityDefiedApp::redrawScreen(bool redrawAll)
{
  (void)redrawAll;
  if (view == MAIN_MENU) {
    redrawMainMenu();
  } else if (view == LEVEL_SELECT) {
    redrawLevelSelect();
  } else if (view == PAUSE_MENU) {
    redrawPauseMenu();
  } else if (view == OPTIONS) {
    redrawOptions();
  } else if (view == HELP) {
    redrawHelp();
  } else if (view == HELP_PAGE) {
    redrawHelpPage();
  } else if (view == ABOUT) {
    redrawAbout();
  } else if (view == CONFIRM) {
    redrawConfirm();
  } else if (view == NOTICE) {
    redrawNotice();
  } else if (view == BENCHMARK_RESULT) {
    redrawBenchmarkResult();
  } else if (view == NAME_ENTRY) {
    redrawNameEntry();
  } else if (view == FINISH_RESULT) {
    redrawFinishResult();
  } else if (view == HIGHSCORE) {
    redrawHighscores();
  } else if (view == RIDE && session != NULL) {
    if (pipelineCleanupPending) {
      return;
    }
    uint32_t renderStartedAt = micros();
    session->render(millis());
    drawPerformanceOverlay();
    uint32_t renderDurationUs = micros() - renderStartedAt;
    if (pipelineActive) {
      recordRenderedFrame(renderStartedAt, renderDurationUs);
      const char* error = NULL;
      if (!submitRenderedFrame(error)) {
        failPerformanceSample(error);
        pipelineError = error;
      }
    }
  } else if (session != NULL) {
    session->render(millis());
  } else {
    lcd.fillScreen(TFT_WHITE);
    lcd.setTextColor(TFT_RED, TFT_WHITE);
    lcd.setTextDatum(MC_DATUM);
    lcd.drawString("Gravity Defied allocation failed",
                   lcd.width() / 2, lcd.height() / 2, 2);
  }
}
#endif  // BUILD_GAMES
