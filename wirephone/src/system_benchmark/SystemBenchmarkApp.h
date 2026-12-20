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

#pragma once

#include "../../GUI.h"
#include "SystemBenchmarkTypes.h"

class SystemBenchmarkEngine;
class SystemBenchmarkStore;

class SystemBenchmarkApp : public WiPhoneApp {
public:
  SystemBenchmarkApp(LCD& display, ControlState& state);
  virtual ~SystemBenchmarkApp();

  ActionID_t getId() {
    return GUI_APP_SYSTEM_BENCHMARK;
  }
  appEventResult processEvent(EventType event);
  void redrawScreen(bool redrawAll = false);
  void onSuspend(uint32_t now);
  bool handlesScreenPush() const;
  bool allowsScreenRedraw() const;
  bool suspendComplete() const;

  bool startForTest(bool extended, uint32_t diagnosticMask,
                    const char*& error);
  bool resultForTest(const SystemBenchmarkRunResult*& run,
                     uint64_t& totalUs, uint32_t& offset,
                     const char*& error) const;
  void baselineForTest(uint8_t& status, uint32_t& globalScore,
                       int32_t& deltaBasisPoints) const;
  bool isRunningForTest() const;

private:
  enum View {
    MAIN_MENU,
    EXTENDED_CONFIRM,
    RUN_PROGRESS,
    RESULT_SUMMARY,
    RESULT_DETAILS,
    BASELINE_VIEW,
    BASELINE_CONFIRM,
    NOTICE
  };

  enum BaselineAction : uint8_t {
    SAVE_BASELINE,
    CLEAR_BASELINE
  };

  SystemBenchmarkEngine* engine;
  SystemBenchmarkStore* store;
  View view;
  View noticeReturn;
  BaselineAction baselineAction;
  int choice;
  int detailPage;
  uint32_t extendedMask;
  const char* notice;
  bool redrawPending;
  bool suspendPending;

  EventType navigationEvent(EventType event) const;
  bool startRun(bool extended, uint32_t diagnosticMask,
                const char*& error);
  void loadBaseline();
  bool makeBaselineRecord();
  void changeView(View next);
  void drawMenu(const char* title, const char* const* labels,
                int count, int selected, int top, int spacing);
  void redrawMainMenu();
  void redrawExtendedConfirm();
  void redrawProgress();
  void redrawResultSummary();
  void redrawResultDetails();
  void redrawBaseline();
  void redrawBaselineConfirm();
  void redrawNotice();
};
