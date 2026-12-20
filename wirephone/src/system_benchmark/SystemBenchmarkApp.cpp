/*
Copyright © 2019, 2020, 2021, 2022 HackEDA, Inc.
Licensed under the WiPhone Public License v.1.0 (the "License"); you
may not use this file except in compliance with the License. You may
obtain a copy of the License at
https://wiphone.io/WiPhone_Public_License_v1.0.txt.

Unless required by applicable law or agreed to in writing, software,
hardware or documentation distributed under the License is distributed
on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND,
either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/

#include "SystemBenchmarkApp.h"

#include "SystemBenchmarkBuildIdentity.h"
#include "SystemBenchmarkDiagnostics.h"
#include "SystemBenchmarkEngine.h"
#include "SystemBenchmarkProfile.h"
#include "SystemBenchmarkStore.h"

#include "../../config.h"

#include <stdio.h>
#include <string.h>

namespace {

const char* const MAIN_LABELS[] = {
  "Run Standard",
  "Run Extended",
  "Last result",
  "Baseline",
  "Exit"
};

const uint32_t EXTENDED_BITS[] = {
  SystemBenchmarkDiagnostics::DIAG_SPIFFS,
  SystemBenchmarkDiagnostics::DIAG_SD,
  SystemBenchmarkDiagnostics::DIAG_LCD_DMA,
  SystemBenchmarkDiagnostics::DIAG_NETWORK
};

const char* runStatusText(SystemBenchmarkRunStatus status)
{
  switch (status) {
    case SYSTEM_BENCHMARK_PASS: return "PASS";
    case SYSTEM_BENCHMARK_CALIBRATION: return "CALIBRATION";
    case SYSTEM_BENCHMARK_INVALID: return "INVALID";
    case SYSTEM_BENCHMARK_BLOCKED: return "BLOCKED";
    case SYSTEM_BENCHMARK_FAIL: return "FAIL";
    case SYSTEM_BENCHMARK_UNSAFE: return "UNSAFE";
    case SYSTEM_BENCHMARK_CANCELLED: return "CANCELLED";
    case SYSTEM_BENCHMARK_RUNNING: return "RUNNING";
    default: return "NOT RUN";
  }
}

uint16_t runStatusColor(SystemBenchmarkRunStatus status)
{
  if (status == SYSTEM_BENCHMARK_PASS) {
    return TFT_DARKGREEN;
  }
  if (status == SYSTEM_BENCHMARK_BLOCKED ||
      status == SYSTEM_BENCHMARK_CALIBRATION ||
      status == SYSTEM_BENCHMARK_CANCELLED) {
    return TFT_ORANGE;
  }
  return TFT_RED;
}

const char* extendedStatusText(const SystemBenchmarkExtendedResult& extended)
{
  bool anyPass = false;
  bool anyFailure = false;
  bool anyUnsafe = !extended.safeCleanup;
  for (uint8_t index = 0; index < extended.diagnosticCount; ++index) {
    anyPass = anyPass || extended.diagnostics[index].status ==
        SYSTEM_BENCHMARK_DIAGNOSTIC_PASS;
    anyFailure = anyFailure || extended.diagnostics[index].status ==
        SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL;
    anyUnsafe = anyUnsafe || extended.diagnostics[index].status ==
        SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE;
  }
  if (anyUnsafe) {
    return "Extended: UNSAFE";
  }
  if (anyFailure) {
    return "Extended: DIAG FAIL";
  }
  return anyPass ? "Extended: PASS" : "Extended: SKIP";
}

uint16_t extendedStatusColor(const SystemBenchmarkExtendedResult& extended)
{
  for (uint8_t index = 0; index < extended.diagnosticCount; ++index) {
    if (extended.diagnostics[index].status ==
            SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE ||
        extended.diagnostics[index].status ==
            SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL) {
      return TFT_RED;
    }
  }
  return extended.safeCleanup ? TFT_DARKGREEN : TFT_RED;
}

const char* diagnosticStatusText(SystemBenchmarkDiagnosticStatus status)
{
  switch (status) {
    case SYSTEM_BENCHMARK_DIAGNOSTIC_PASS: return "PASS";
    case SYSTEM_BENCHMARK_DIAGNOSTIC_SKIP: return "SKIP";
    case SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL: return "FAIL";
    case SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE: return "UNSAFE";
    default: return "NOT RUN";
  }
}

const char* baselineStatusText(SystemBenchmarkStore::LoadStatus status)
{
  switch (status) {
    case SystemBenchmarkStore::BASELINE_MATCH: return "Compatible";
    case SystemBenchmarkStore::BASELINE_INCOMPATIBLE: return "Incompatible";
    case SystemBenchmarkStore::BASELINE_CORRUPT: return "Corrupt";
    default: return "Not saved";
  }
}

void copyField(char* destination, size_t capacity, const char* source)
{
  if (capacity == 0u) {
    return;
  }
  strncpy(destination, source != NULL ? source : "", capacity - 1u);
  destination[capacity - 1u] = '\0';
}

} // namespace

SystemBenchmarkApp::SystemBenchmarkApp(LCD& display, ControlState& state)
  : WiPhoneApp(display, state), engine(NULL), store(NULL), view(MAIN_MENU),
    noticeReturn(MAIN_MENU), baselineAction(SAVE_BASELINE), choice(0),
    detailPage(0), extendedMask(0), notice(NULL), redrawPending(false),
    suspendPending(false)
{
  engine = new SystemBenchmarkEngine(display);
  store = new SystemBenchmarkStore();
  controlState.setInputState(InputType::Numeric);
  controlState.msAppTimerEventPeriod = 0;
  controlState.msAppTimerEventLast = millis();
  if (store != NULL) {
    store->load(SYSTEM_BENCHMARK_STANDARD_PROFILE.crc, 0u);
  }
}

SystemBenchmarkApp::~SystemBenchmarkApp()
{
  delete engine;
  engine = NULL;
  delete store;
  store = NULL;
}

appEventResult SystemBenchmarkApp::processEvent(EventType event)
{
  uint32_t now = millis();
  if (event == SCREEN_SLEEP_EVENT) {
    onSuspend(now);
    return DO_NOTHING;
  }

  if (event == APP_TIMER_EVENT && engine != NULL && engine->isRunning()) {
    uint8_t previousTest = engine->currentTestIndex();
    SystemBenchmarkEngine::Phase previousPhase = engine->getPhase();
    bool changed = engine->service();
    if (engine->hasResult()) {
      controlState.msAppTimerEventPeriod = 0;
      loadBaseline();
      suspendPending = false;
      changeView(RESULT_SUMMARY);
      return engine->allowsUiRedraw() ? REDRAW_SCREEN : DO_NOTHING;
    }
    if (changed && engine->allowsUiRedraw() &&
        (previousTest != engine->currentTestIndex() ||
         previousPhase != engine->getPhase())) {
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (engine != NULL && engine->hasResult() && !engine->isSafe()) {
    return DO_NOTHING;
  }

  EventType key = navigationEvent(event);
  if (view == RUN_PROGRESS) {
    if (LOGIC_BUTTON_BACK(key)) {
      onSuspend(now);
      return engine == NULL || engine->allowsUiRedraw()
          ? REDRAW_SCREEN : DO_NOTHING;
    }
    return DO_NOTHING;
  }

  if (view == MAIN_MENU) {
    if (key == WIPHONE_KEY_UP || key == WIPHONE_KEY_DOWN) {
      int direction = key == WIPHONE_KEY_DOWN ? 1 : -1;
      choice = (choice + direction + 5) % 5;
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_BACK(key)) {
      return EXIT_APP;
    }
    if (LOGIC_BUTTON_OK(key) || key == WIPHONE_KEY_RIGHT) {
      if (choice == 0) {
        const char* error = NULL;
        if (!startRun(false, 0u, error)) {
          notice = error != NULL ? error : "Cannot start benchmark";
          noticeReturn = MAIN_MENU;
          changeView(NOTICE);
        }
      } else if (choice == 1) {
        choice = 0;
        changeView(EXTENDED_CONFIRM);
      } else if (choice == 2) {
        if (engine != NULL && engine->hasResult()) {
          changeView(RESULT_SUMMARY);
        } else {
          notice = "No result in memory";
          noticeReturn = MAIN_MENU;
          changeView(NOTICE);
        }
      } else if (choice == 3) {
        choice = 0;
        changeView(BASELINE_VIEW);
      } else {
        return EXIT_APP;
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == EXTENDED_CONFIRM) {
    if (key == WIPHONE_KEY_UP || key == WIPHONE_KEY_DOWN) {
      int direction = key == WIPHONE_KEY_DOWN ? 1 : -1;
      choice = (choice + direction + 5) % 5;
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_BACK(key)) {
      choice = 1;
      changeView(MAIN_MENU);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(key) || key == WIPHONE_KEY_RIGHT) {
      if (choice < 4) {
        extendedMask ^= EXTENDED_BITS[choice];
      } else {
        const char* error = NULL;
        if (!startRun(true, extendedMask, error)) {
          notice = error != NULL ? error : "Cannot start diagnostics";
          noticeReturn = EXTENDED_CONFIRM;
          changeView(NOTICE);
        }
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == RESULT_SUMMARY) {
    if (LOGIC_BUTTON_BACK(key)) {
      choice = 2;
      changeView(MAIN_MENU);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(key) || key == WIPHONE_KEY_RIGHT) {
      detailPage = 0;
      changeView(RESULT_DETAILS);
      return REDRAW_SCREEN;
    }
    if (key == WIPHONE_KEY_DOWN) {
      choice = 0;
      changeView(BASELINE_VIEW);
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == RESULT_DETAILS) {
    int pageCount = engine != NULL && engine->isExtended() ? 5 : 4;
    if (LOGIC_BUTTON_BACK(key)) {
      changeView(RESULT_SUMMARY);
      return REDRAW_SCREEN;
    }
    if (key == WIPHONE_KEY_LEFT || key == WIPHONE_KEY_UP) {
      detailPage = (detailPage + pageCount - 1) % pageCount;
      return REDRAW_SCREEN;
    }
    if (key == WIPHONE_KEY_RIGHT || key == WIPHONE_KEY_DOWN ||
        LOGIC_BUTTON_OK(key)) {
      detailPage = (detailPage + 1) % pageCount;
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == BASELINE_VIEW) {
    if (key == WIPHONE_KEY_UP || key == WIPHONE_KEY_DOWN) {
      int direction = key == WIPHONE_KEY_DOWN ? 1 : -1;
      choice = (choice + direction + 3) % 3;
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_BACK(key)) {
      choice = 3;
      changeView(MAIN_MENU);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(key) || key == WIPHONE_KEY_RIGHT) {
      if (choice == 0) {
        if (engine == NULL || !engine->scoresAvailable()) {
          notice = "Only a safe PASS can be saved";
          noticeReturn = BASELINE_VIEW;
          changeView(NOTICE);
        } else {
          baselineAction = SAVE_BASELINE;
          choice = 1;
          changeView(BASELINE_CONFIRM);
        }
      } else if (choice == 1) {
        if (store == NULL || store->status() ==
            SystemBenchmarkStore::BASELINE_NONE) {
          notice = "No baseline to clear";
          noticeReturn = BASELINE_VIEW;
          changeView(NOTICE);
        } else {
          baselineAction = CLEAR_BASELINE;
          choice = 1;
          changeView(BASELINE_CONFIRM);
        }
      } else {
        choice = 3;
        changeView(MAIN_MENU);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == BASELINE_CONFIRM) {
    if (key == WIPHONE_KEY_UP || key == WIPHONE_KEY_DOWN) {
      choice = 1 - choice;
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_BACK(key)) {
      choice = 0;
      changeView(BASELINE_VIEW);
      return REDRAW_SCREEN;
    }
    if (LOGIC_BUTTON_OK(key) || key == WIPHONE_KEY_RIGHT) {
      if (choice == 0) {
        bool success = baselineAction == SAVE_BASELINE
            ? makeBaselineRecord()
            : (store != NULL && store->clear());
        notice = success
            ? (baselineAction == SAVE_BASELINE
                ? "Baseline saved" : "Baseline cleared")
            : "Baseline update failed";
        noticeReturn = BASELINE_VIEW;
        changeView(NOTICE);
      } else {
        choice = 0;
        changeView(BASELINE_VIEW);
      }
      return REDRAW_SCREEN;
    }
    return DO_NOTHING;
  }

  if (view == NOTICE && (LOGIC_BUTTON_OK(key) ||
                         LOGIC_BUTTON_BACK(key))) {
    changeView(noticeReturn);
    return REDRAW_SCREEN;
  }
  return DO_NOTHING;
}

void SystemBenchmarkApp::redrawScreen(bool redrawAll)
{
  (void)redrawAll;
  if (view == MAIN_MENU) {
    redrawMainMenu();
  } else if (view == EXTENDED_CONFIRM) {
    redrawExtendedConfirm();
  } else if (view == RUN_PROGRESS) {
    redrawProgress();
  } else if (view == RESULT_SUMMARY) {
    redrawResultSummary();
  } else if (view == RESULT_DETAILS) {
    redrawResultDetails();
  } else if (view == BASELINE_VIEW) {
    redrawBaseline();
  } else if (view == BASELINE_CONFIRM) {
    redrawBaselineConfirm();
  } else {
    redrawNotice();
  }
}

void SystemBenchmarkApp::onSuspend(uint32_t now)
{
  (void)now;
  if (engine != NULL && engine->isRunning()) {
    engine->cancel();
    suspendPending = true;
    controlState.msAppTimerEventPeriod = 1;
    controlState.msAppTimerEventLast = millis();
  }
}

bool SystemBenchmarkApp::handlesScreenPush() const
{
  return engine != NULL && engine->ownsDisplay();
}

bool SystemBenchmarkApp::allowsScreenRedraw() const
{
  return engine == NULL || engine->allowsUiRedraw();
}

bool SystemBenchmarkApp::suspendComplete() const
{
  return engine == NULL || (!engine->isRunning() && engine->isSafe());
}

bool SystemBenchmarkApp::startForTest(
    bool extended, uint32_t diagnosticMask, const char*& error)
{
  return startRun(extended, diagnosticMask, error);
}

bool SystemBenchmarkApp::resultForTest(
    const SystemBenchmarkRunResult*& run, uint64_t& totalUs,
    uint32_t& offset, const char*& error) const
{
  run = NULL;
  totalUs = 0;
  offset = 0;
  if (engine == NULL) {
    error = "SYSTEM_BENCH_NO_ENGINE";
    return false;
  }
  if (engine->isRunning()) {
    error = NULL;
    return true;
  }
  if (!engine->hasResult()) {
    error = "SYSTEM_BENCH_NO_RESULT";
    return false;
  }
  run = &engine->getResult();
  totalUs = engine->totalDurationUs();
  offset = engine->appOffset();
  error = engine->lastError();
  return true;
}

void SystemBenchmarkApp::baselineForTest(
    uint8_t& status, uint32_t& globalScore,
    int32_t& deltaBasisPoints) const
{
  status = store != NULL ? static_cast<uint8_t>(store->status())
                         : static_cast<uint8_t>(SystemBenchmarkStore::BASELINE_NONE);
  globalScore = 0;
  deltaBasisPoints = 0;
  if (store == NULL || store->status() == SystemBenchmarkStore::BASELINE_NONE ||
      store->status() == SystemBenchmarkStore::BASELINE_CORRUPT) {
    return;
  }
  globalScore = store->record().globalScore;
  if (engine != NULL && engine->hasResult()) {
    deltaBasisPoints = store->globalDeltaBasisPoints(
        engine->getResult().globalScore);
  }
}

bool SystemBenchmarkApp::isRunningForTest() const
{
  return engine != NULL && (engine->isRunning() || !engine->isSafe());
}

EventType SystemBenchmarkApp::navigationEvent(EventType event) const
{
  switch (event) {
    case '2': return WIPHONE_KEY_UP;
    case '8': return WIPHONE_KEY_DOWN;
    case '4': return WIPHONE_KEY_LEFT;
    case '6': return WIPHONE_KEY_RIGHT;
    case '5': return WIPHONE_KEY_OK;
    case '0': return WIPHONE_KEY_BACK;
    default: return event;
  }
}

bool SystemBenchmarkApp::startRun(
    bool extended, uint32_t diagnosticMask, const char*& error)
{
  if (engine == NULL) {
    error = "SYSTEM_BENCH_NO_ENGINE";
    return false;
  }
  if (engine->hasResult()) {
    engine->clearResult();
  }
  if (!engine->start(extended ? SystemBenchmarkEngine::EXTENDED
                              : SystemBenchmarkEngine::STANDARD,
                     diagnosticMask, error)) {
    return false;
  }
  suspendPending = false;
  redrawPending = false;
  changeView(RUN_PROGRESS);
  controlState.msAppTimerEventPeriod = 1;
  controlState.msAppTimerEventLast = millis();
  return true;
}

void SystemBenchmarkApp::loadBaseline()
{
  if (store == NULL || engine == NULL || !engine->hasResult()) {
    return;
  }
  const SystemBenchmarkRunResult& run = engine->getResult();
  store->load(SYSTEM_BENCHMARK_STANDARD_PROFILE.crc, run.hardwareCrc);
}

bool SystemBenchmarkApp::makeBaselineRecord()
{
  if (store == NULL || engine == NULL || !engine->scoresAvailable()) {
    return false;
  }
  const SystemBenchmarkRunResult& run = engine->getResult();
  SystemBenchmarkStore::Record record;
  memset(&record, 0, sizeof(record));
  copyField(record.profileId, sizeof(record.profileId), run.profileId);
  copyField(record.buildId, sizeof(record.buildId), run.buildId);
  copyField(record.firmware, sizeof(record.firmware), FIRMWARE_VERSION);
  copyField(record.provenance, sizeof(record.provenance),
            SYSTEM_BENCHMARK_BUILD_PROVENANCE);
  record.profileCrc = run.profileCrc;
  record.hardwareCrc = run.hardwareCrc;
  record.workCrc = run.workCrc;
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {
    record.medians[index] = run.tests[index].medianUs;
    record.subtestScores[index] = run.tests[index].score;
  }
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++index) {
    record.domainScores[index] = run.domains[index].score;
  }
  record.globalScore = run.globalScore;
  if (!store->save(record)) {
    return false;
  }
  return store->load(run.profileCrc, run.hardwareCrc) ==
         SystemBenchmarkStore::BASELINE_MATCH;
}

void SystemBenchmarkApp::changeView(View next)
{
  view = next;
  redrawPending = true;
}

void SystemBenchmarkApp::drawMenu(
    const char* title, const char* const* labels, int count,
    int selected, int top, int spacing)
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(title, lcd.width() / 2, 10, 4);
  for (int index = 0; index < count; ++index) {
    lcd.setTextColor(index == selected ? TFT_DARKGREEN : TFT_BLACK,
                     TFT_WHITE);
    lcd.drawString(labels[index], lcd.width() / 2,
                   top + index * spacing, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("2/8 move  5 select  0 back",
                 lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawMainMenu()
{
  drawMenu("System Benchmark", MAIN_LABELS, 5, choice, 70, 42);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString(SYSTEM_BENCHMARK_STANDARD_PROFILE.id,
                 lcd.width() / 2, 42, 1);
}

void SystemBenchmarkApp::redrawExtendedConfirm()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString("Extended diagnostics", lcd.width() / 2, 8, 4);
  const char* labels[4] = {
    "SPIFFS scratch", "SD scratch", "Raw LCD DMA", "Network echo"
  };
  char row[40];
  for (int index = 0; index < 4; ++index) {
    snprintf(row, sizeof(row), "[%c] %s",
             (extendedMask & EXTENDED_BITS[index]) != 0u ? 'x' : ' ',
             labels[index]);
    lcd.setTextColor(choice == index ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(row, lcd.width() / 2, 68 + index * 38, 2);
  }
  lcd.setTextColor(choice == 4 ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
  lcd.drawString("Run selected", lcd.width() / 2, 230, 2);
  lcd.setTextColor(TFT_RED, TFT_WHITE);
  lcd.drawString("Selected storage tests write scratch files",
                 lcd.width() / 2, 265, 1);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("5 toggle/start  0 cancel", lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawProgress()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(engine != NULL && engine->isExtended()
                     ? "Extended benchmark" : "Standard benchmark",
                 lcd.width() / 2, 12, 4);
  if (engine == NULL) {
    lcd.setTextColor(TFT_RED, TFT_WHITE);
    lcd.drawString("Engine unavailable", lcd.width() / 2, 140, 2);
    return;
  }
  char row[48];
  snprintf(row, sizeof(row), "Test %u/%u",
           static_cast<unsigned>(engine->completedTestCount() + 1u),
           static_cast<unsigned>(SYSTEM_BENCHMARK_TEST_COUNT));
  lcd.drawString(row, lcd.width() / 2, 88, 2);
  lcd.setTextColor(TFT_DARKGREEN, TFT_WHITE);
  lcd.drawString(engine->currentTestName(), lcd.width() / 2, 124, 2);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  if (engine->getPhase() == SystemBenchmarkEngine::RUN_TEST) {
    if (engine->currentIterationIsWarmup()) {
      copyField(row, sizeof(row), "Warmup");
    } else {
      snprintf(row, sizeof(row), "Sample %u/%u",
               static_cast<unsigned>(engine->currentIteration()),
               static_cast<unsigned>(SYSTEM_BENCHMARK_REPETITION_COUNT));
    }
  } else {
    snprintf(row, sizeof(row), "Phase %u",
             static_cast<unsigned>(engine->getPhase()));
  }
  lcd.drawString(row, lcd.width() / 2, 164, 2);
  uint16_t width = static_cast<uint16_t>(
      (200u * engine->completedTestCount()) / SYSTEM_BENCHMARK_TEST_COUNT);
  lcd.drawRect(20, 210, 200, 16, TFT_DARKGREY);
  if (width > 2u) {
    lcd.fillRect(21, 211, width - 2u, 14, TFT_DARKGREEN);
  }
  if (suspendPending) {
    lcd.setTextColor(TFT_ORANGE, TFT_WHITE);
    lcd.drawString("Cancelling safely...", lcd.width() / 2, 250, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("0 cancels after the current slice",
                 lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawResultSummary()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  if (engine == NULL || !engine->hasResult()) {
    lcd.setTextColor(TFT_RED, TFT_WHITE);
    lcd.drawString("No result", lcd.width() / 2, 120, 4);
    return;
  }
  const SystemBenchmarkRunResult& run = engine->getResult();
  lcd.setTextColor(runStatusColor(run.status), TFT_WHITE);
  lcd.drawString(runStatusText(run.status), lcd.width() / 2, 12, 4);
  if (run.extended.diagnosticCount != 0u) {
    lcd.setTextColor(extendedStatusColor(run.extended), TFT_WHITE);
    lcd.drawString(extendedStatusText(run.extended), lcd.width() / 2, 46, 2);
  }
  char row[56];
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  snprintf(row, sizeof(row), "Completed: %u/%u",
           static_cast<unsigned>(engine->completedTestCount()),
           static_cast<unsigned>(SYSTEM_BENCHMARK_TEST_COUNT));
  lcd.drawString(row, lcd.width() / 2, 66, 2);
  if (engine->scoresAvailable()) {
    snprintf(row, sizeof(row), "Global score: %u",
             static_cast<unsigned>(run.globalScore));
  } else {
    copyField(row, sizeof(row), "Global score: withheld");
  }
  lcd.drawString(row, lcd.width() / 2, 98, 2);
  snprintf(row, sizeof(row), "Work CRC: %08X",
           static_cast<unsigned>(run.workCrc));
  lcd.drawString(row, lcd.width() / 2, 132, 2);
  snprintf(row, sizeof(row), "Hardware: %08X",
           static_cast<unsigned>(run.hardwareCrc));
  lcd.drawString(row, lcd.width() / 2, 162, 2);
  lcd.setTextColor(run.safeCleanup ? TFT_DARKGREEN : TFT_RED, TFT_WHITE);
  lcd.drawString(run.safeCleanup ? "Cleanup safe" : "Cleanup unsafe",
                 lcd.width() / 2, 198, 2);
  if (!engine->goldensFrozen()) {
    lcd.setTextColor(TFT_ORANGE, TFT_WHITE);
    lcd.drawString("PRECALIBRATION: actual CRCs captured",
                   lcd.width() / 2, 232, 1);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("5 details  8 baseline  0 menu",
                 lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawResultDetails()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  char title[32];
  int pageCount = engine != NULL && engine->isExtended() ? 5 : 4;
  snprintf(title, sizeof(title), "Result details %d/%d",
           detailPage + 1, pageCount);
  lcd.drawString(title, lcd.width() / 2, 8, 4);
  if (engine == NULL || !engine->hasResult()) {
    return;
  }
  const SystemBenchmarkRunResult& run = engine->getResult();
  if (detailPage < 3) {
    static const uint8_t FIRST[] = { 0, 5, 11 };
    static const uint8_t COUNT[] = { 5, 6, 6 };
    uint8_t first = FIRST[detailPage];
    char row[52];
    lcd.setTextDatum(TL_DATUM);
    for (uint8_t item = 0; item < COUNT[detailPage]; ++item) {
      uint8_t index = first + item;
      snprintf(row, sizeof(row), "%02u %-15.15s %8u us",
               static_cast<unsigned>(index + 1u),
               SYSTEM_BENCHMARK_TESTS[index].name,
               static_cast<unsigned>(run.tests[index].medianUs));
      lcd.setTextColor(run.tests[index].status == SYSTEM_BENCHMARK_PASS
                           ? TFT_BLACK : TFT_RED,
                       TFT_WHITE);
      lcd.drawString(row, 4, 60 + item * 36, 1);
      snprintf(row, sizeof(row), "    CRC %08X  score %u",
               static_cast<unsigned>(run.tests[index].actualCrc),
               static_cast<unsigned>(run.tests[index].score));
      lcd.drawString(row, 4, 75 + item * 36, 1);
    }
  } else if (detailPage == 3) {
    char row[56];
    lcd.setTextDatum(TC_DATUM);
    lcd.setTextColor(TFT_BLACK, TFT_WHITE);
    lcd.drawString(run.profileId, lcd.width() / 2, 65, 2);
    lcd.drawString(run.buildId, lcd.width() / 2, 94, 2);
    snprintf(row, sizeof(row), "Profile CRC %08X",
             static_cast<unsigned>(run.profileCrc));
    lcd.drawString(row, lcd.width() / 2, 130, 2);
    snprintf(row, sizeof(row), "Hardware CRC %08X",
             static_cast<unsigned>(run.hardwareCrc));
    lcd.drawString(row, lcd.width() / 2, 160, 2);
    snprintf(row, sizeof(row), "Work CRC %08X",
             static_cast<unsigned>(run.workCrc));
    lcd.drawString(row, lcd.width() / 2, 190, 2);
    snprintf(row, sizeof(row), "Time %llu ms",
             static_cast<unsigned long long>(engine->totalDurationUs() / 1000u));
    lcd.drawString(row, lcd.width() / 2, 220, 2);
  } else {
    char row[64];
    lcd.setTextDatum(TL_DATUM);
    for (uint8_t index = 0; index < run.extended.diagnosticCount; ++index) {
      const SystemBenchmarkDiagnosticResult& diagnostic =
          run.extended.diagnostics[index];
      const SystemBenchmarkExtendedDiagnosticDescriptor& descriptor =
          SYSTEM_BENCHMARK_EXTENDED_PROFILE.diagnostics[index];
      bool failed = diagnostic.status == SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL ||
                    diagnostic.status == SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE;
      lcd.setTextColor(failed ? TFT_RED : TFT_BLACK, TFT_WHITE);
      snprintf(row, sizeof(row), "%u %-14.14s %s",
               static_cast<unsigned>(index + 1u), descriptor.identifier,
               diagnosticStatusText(diagnostic.status));
      lcd.drawString(row, 4, 43 + index * 38, 1);
      snprintf(row, sizeof(row), "  %-20.20s %u us",
               diagnostic.error != NULL ? diagnostic.error : "-",
               static_cast<unsigned>(diagnostic.durationUs));
      lcd.drawString(row, 4, 58 + index * 38, 1);
    }
  }
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("2/4 previous  8/6 next  0 back",
                 lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawBaseline()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString("Baseline", lcd.width() / 2, 8, 4);
  SystemBenchmarkStore::LoadStatus status = store != NULL
      ? store->status() : SystemBenchmarkStore::BASELINE_NONE;
  lcd.setTextColor(status == SystemBenchmarkStore::BASELINE_MATCH
                       ? TFT_DARKGREEN
                       : (status == SystemBenchmarkStore::BASELINE_CORRUPT
                              ? TFT_RED : TFT_ORANGE),
                   TFT_WHITE);
  lcd.drawString(baselineStatusText(status), lcd.width() / 2, 56, 2);
  char row[52];
  if (store != NULL && status != SystemBenchmarkStore::BASELINE_NONE &&
      status != SystemBenchmarkStore::BASELINE_CORRUPT) {
    lcd.setTextColor(TFT_BLACK, TFT_WHITE);
    snprintf(row, sizeof(row), "Saved score: %u",
             static_cast<unsigned>(store->record().globalScore));
    lcd.drawString(row, lcd.width() / 2, 86, 2);
    lcd.drawString(store->record().buildId, lcd.width() / 2, 112, 1);
    if (status == SystemBenchmarkStore::BASELINE_MATCH &&
        engine != NULL && engine->scoresAvailable()) {
      int32_t basisPoints = store->globalDeltaBasisPoints(
          engine->getResult().globalScore);
      snprintf(row, sizeof(row), "Delta: %c%ld.%02ld%%",
               basisPoints >= 0 ? '+' : '-',
               static_cast<long>(labs(basisPoints) / 100),
               static_cast<long>(labs(basisPoints) % 100));
      lcd.drawString(row, lcd.width() / 2, 136, 2);
    }
  }
  const char* labels[] = { "Save current PASS", "Clear saved", "Back" };
  for (int index = 0; index < 3; ++index) {
    lcd.setTextColor(choice == index ? TFT_DARKGREEN : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[index], lcd.width() / 2, 188 + index * 34, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("5 select  0 back", lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawBaselineConfirm()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_RED, TFT_WHITE);
  lcd.drawString(baselineAction == SAVE_BASELINE
                     ? "Save baseline?" : "Clear baseline?",
                 lcd.width() / 2, 24, 4);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(baselineAction == SAVE_BASELINE
                     ? "Replace the compatible saved result"
                     : "Delete the saved comparison result",
                 lcd.width() / 2, 105, 2);
  const char* labels[] = { "Confirm", "Cancel" };
  for (int index = 0; index < 2; ++index) {
    lcd.setTextColor(choice == index ? TFT_RED : TFT_BLACK, TFT_WHITE);
    lcd.drawString(labels[index], lcd.width() / 2, 180 + index * 42, 2);
  }
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("2/8 move  5 select  0 cancel",
                 lcd.width() / 2, 298, 1);
}

void SystemBenchmarkApp::redrawNotice()
{
  lcd.fillScreen(TFT_WHITE);
  lcd.setTextDatum(MC_DATUM);
  lcd.setTextColor(TFT_BLACK, TFT_WHITE);
  lcd.drawString(notice != NULL ? notice : "System Benchmark",
                 lcd.width() / 2, lcd.height() / 2, 2);
  lcd.setTextDatum(TC_DATUM);
  lcd.setTextColor(TFT_DARKGREY, TFT_WHITE);
  lcd.drawString("5/0 continue", lcd.width() / 2, 298, 1);
}
