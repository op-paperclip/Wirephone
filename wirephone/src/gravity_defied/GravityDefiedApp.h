/*
 * WiPhone application adapter for Gravity Defied.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0. The original game's
 * artwork and levels belong to Codebrew Software and are not covered by it.
 */
#pragma once

#include "../../config.h"

#ifdef BUILD_GAMES

#include "../../GUI.h"
#include "benchmark/GravityBenchmarkDisplay.h"
#include "core/GravitySession.h"

class GravityDefiedApp : public WiPhoneApp {
public:
  GravityDefiedApp(LCD& display, ControlState& state);
  virtual ~GravityDefiedApp();

  ActionID_t getId() {
    return GUI_APP_GRAVITY_DEFIED;
  }
  appEventResult processEvent(EventType event);
  void redrawScreen(bool redrawAll = false);
  void onSuspend(uint32_t now);
  bool handlesScreenPush() const;
#ifdef WIPHONE_TEST_HARNESS
  void getTestState(uint8_t& appView, uint8_t& sessionState,
                    int8_t& set, int8_t& track, int8_t& league,
                    int8_t& openTrack, int8_t& openLeague,
                    uint32_t& elapsedMs) const;
  bool startLevelForTest(int set, int track, int league, uint32_t now);
  bool startPerformanceSampleForTest(const char*& error);
  bool getPerformanceSampleForTest(
      bool& ready, bool& passed, const char*& error,
      uint32_t& intervals, uint32_t& frames, uint32_t& wallUs,
      uint32_t& renderCount, uint64_t& renderSumUs,
      uint32_t& renderMinUs, uint32_t& renderMaxUs,
      uint32_t& lcdCount, uint64_t& lcdSumUs,
      uint32_t& lcdMinUs, uint32_t& lcdMaxUs,
      uint32_t& lateCount, uint64_t& lateSumUs,
      uint32_t& lateMaxUs, uint32_t& totalCompletions) const;
  void clearPerformanceSampleForTest();
#endif

private:
  enum View {
    LEVEL_SELECT = 0,
    RIDE = 1,
    NAME_ENTRY = 2,
    FINISH_RESULT = 3,
    HIGHSCORE = 4,
    MAIN_MENU = 5,
    PAUSE_MENU = 6,
    OPTIONS = 7,
    HELP = 8,
    HELP_PAGE = 9,
    ABOUT = 10,
    CONFIRM = 11,
    NOTICE = 12,
    BENCHMARK_RESULT = 13
  };
  enum PendingAction {
    CLEAR_RECORDS,
    FULL_RESET
  };
  enum NoticeType {
    LOCKED_SELECTION,
    RECORDS_CLEARED,
    GAME_DATA_ERROR,
    SAVE_FAILED
  };
  enum {
    SET_COUNT = 3,
    LEAGUE_COUNT = 4,
    MAX_TRACKS = 16
  };

  struct Record {
    uint32_t elapsedMs;
    char name[4];
  };

  struct PerformanceTiming {
    uint32_t count;
    uint64_t sumUs;
    uint32_t minUs;
    uint32_t maxUs;

    void reset();
    void add(uint32_t durationUs);
    uint32_t reportedMin() const;
  };

  GravitySession* session;
  View view;
  View optionsReturn;
  View helpReturn;
  View noticeReturn;
  PendingAction pendingAction;
  NoticeType noticeType;
  int selectedSet;
  int selectedTrack;
  int selectedTrackBySet[SET_COUNT];
  int selectedLeague;
  int maxUnlockedLeague;
  int maxUnlockedTrack[SET_COUNT];
  uint16_t completedMask[SET_COUNT];

  Record records[LEAGUE_COUNT][SET_COUNT][MAX_TRACKS][3];
  char initials[4];
  GravitySession::Settings gameSettings;
  bool showFpsCounter;

  GravityBenchmarkDisplay displayPipeline;
  TFT_eSprite* rideSprite;
  uint8_t* originalFrameBuffer;
  uint8_t* alternateFrameBuffer;
  uint8_t* transferFrameBuffer;
  bool pipelineActive;
  bool pipelineCleanupPending;
  const char* pipelineError;
  uint32_t completedFrames;
  uint32_t recentCompletions[21];
  uint8_t recentCompletionCount;
  uint8_t recentCompletionNext;
  uint32_t displayedFpsMilli;
  uint32_t lastLcdDurationUs;
  uint32_t nextRenderDeadlineUs;
  bool renderDeadlineValid;
  bool pendingRenderTimingValid;
  uint32_t pendingRenderDurationUs;
  uint32_t pendingRenderLatenessUs;
  bool inFlightRenderTimingValid;
  uint32_t inFlightRenderDurationUs;
  uint32_t inFlightRenderLatenessUs;

  bool performanceSampleActive;
  bool performanceSampleReady;
  bool performanceSamplePassed;
  const char* performanceSampleError;
  uint32_t performanceFirstCompletionAt;
  uint32_t performanceLastCompletionAt;
  uint32_t performanceIntervals;
  uint32_t performanceFrames;
  PerformanceTiming performanceRender;
  PerformanceTiming performanceLcd;
  uint32_t performanceLateCount;
  uint64_t performanceLateSumUs;
  uint32_t performanceLateMaxUs;

  bool menuBenchmarkActive;

  uint32_t finishTimeMs;
  int finishRank;
  int nameCursor;
  int resultChoice;
  int scoreLeague;
  int mainChoice;
  int pauseChoice;
  int optionsChoice;
  int helpChoice;
  int helpPage;
  int confirmChoice;

  bool finishHandled;
  bool finishUnlockedTrack;
  bool finishUnlockedLeague;
  bool progressDirty;
  bool recordsDirty;
  bool configDirty;
  bool testLevelActive;
  int testPreviousSet;
  int testPreviousTrack;
  int testPreviousLeague;

  void resetProgressDefaults();
  void resetRecordDefaults();
  void resetConfigDefaults();
  void loadProgress();
  bool saveProgress();
  void loadRecords();
  bool saveRecords();
  void loadConfig();
  bool saveConfig();
  bool clearRecords();
  bool fullReset();

  int insertRecord(int league, int set, int track, uint32_t elapsedMs,
                   const char* name);
  bool updateFinishRecordName();
  void leaveTestLevel();
  bool startSelected(uint32_t now);
  bool markFinished();
  void startNextOrSelect(uint32_t now);
  void openFinishScreen(uint32_t now);

  void changeView(View next, uint32_t now);
  bool acquireRidePipeline(const char*& error);
  bool releaseRidePipeline(const char*& error);
  bool pollRideCompletion(const char*& error);
  bool submitRenderedFrame(const char*& error);
  void recordCompletedFrame(uint32_t completedAtUs, uint32_t durationUs);
  void recordRenderedFrame(uint32_t startedAtUs, uint32_t durationUs);
  void resetPerformanceCounters();
  bool startPerformanceSample(const char*& error);
  void clearPerformanceSample();
  bool startMenuBenchmark(uint32_t now, const char*& error);
  void drawPerformanceOverlay();
  void failPerformanceSample(const char* error);
  void openOptions(View returnView, uint32_t now);
  void openHelp(View returnView, uint32_t now);
  void showNotice(NoticeType type, View returnView, uint32_t now);
  void resumeRide(uint32_t now);
  appEventResult processRideEvent(EventType event, uint32_t now);
  appEventResult processMenuEvent(EventType event, uint32_t now);

  void redrawMainMenu();
  void redrawLevelSelect();
  void redrawPauseMenu();
  void redrawOptions();
  void redrawHelp();
  void redrawHelpPage();
  void redrawAbout();
  void redrawConfirm();
  void redrawNotice();
  void redrawBenchmarkResult();
  void redrawNameEntry();
  void redrawFinishResult();
  void redrawHighscores();
  void drawMenu(const char* title, const char* const* labels,
                int count, int selected, int top, int spacing);
  void drawRasterOverlay();

  static void formatTime(uint32_t elapsedMs, char* destination,
                         size_t destinationSize);
};
#endif  // BUILD_GAMES
