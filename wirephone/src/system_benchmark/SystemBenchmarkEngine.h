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

#include "SystemBenchmarkDiagnostics.h"
#include "SystemBenchmarkKernels.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

class TFT_eSPI;

class SystemBenchmarkEngine {
public:
  enum Profile : uint8_t {
    STANDARD,
    EXTENDED
  };

  enum Phase : uint8_t {
    IDLE,
    PREFLIGHT,
    ALLOCATE,
    RUN_TEST,
    SCORE,
    START_DIAGNOSTICS,
    RUN_DIAGNOSTICS,
    CLEANUP,
    RESULT
  };

  explicit SystemBenchmarkEngine(TFT_eSPI& display);
  ~SystemBenchmarkEngine();

  bool start(Profile profile, uint32_t diagnosticMask, const char*& error);
  bool service();
  void cancel();
  void clearResult();

  bool isRunning() const;
  bool hasResult() const;
  bool ownsDisplay() const;
  bool allowsUiRedraw() const;
  bool isSafe() const;
  bool isExtended() const;
  bool goldensFrozen() const;
  bool scoresAvailable() const;

  Phase getPhase() const;
  uint8_t currentTestIndex() const;
  uint8_t completedTestCount() const;
  uint8_t currentIteration() const;
  bool currentIterationIsWarmup() const;
  const char* currentTestName() const;
  const char* lastError() const;
  uint32_t diagnosticMask() const;
  uint32_t appOffset() const;
  uint64_t totalDurationUs() const;

  const SystemBenchmarkRunResult& getResult() const;
  const SystemBenchmarkDiagnostics::PassiveTelemetry& getTelemetry() const;

private:
  struct WorkerContext {
    SystemBenchmarkDualIntWork work;
    TaskHandle_t task;
    SemaphoreHandle_t done;
    SemaphoreHandle_t stopped;
    volatile bool stop;
  };

  TFT_eSPI& display;
  Phase phase;
  Profile selectedProfile;
  SystemBenchmarkRunResult result;
  SystemBenchmarkDiagnostics diagnostics;
  SystemBenchmarkMemoryBuffers memory;
  SystemBenchmarkStorageReadPlan storagePlan;
  WorkerContext* workers[2];
  G722_ENC_CTX g722Encoder;
  G722_DEC_CTX g722Decoder;

  int16_t* pcm;
  uint8_t* encoded;
  int16_t* decoded;
  uint8_t* flashBuffer;
  uint16_t* frameBuffer;

  uint8_t testIndex;
  uint8_t iteration;
  uint8_t completedTests;
  uint32_t requestedDiagnosticMask;
  uint32_t appPartitionOffset;
  uint32_t firstActualCrc;
  uint64_t runStartedUs;
  uint64_t runFinishedUs;
  const char* errorText;
  bool cancelRequested;
  bool resultPending;
  bool resourcesAllocated;

  static void workerTask(void* argument);

  bool preflight();
  bool allocateResources();
  void releaseResources();
  bool stopWorkers();
  bool runOneIteration(uint32_t& durationUs, uint32_t& actualCrc);
  bool runDualInt();
  bool renderGraphicsScenes();
  bool finalizeTestIteration(uint32_t durationUs, uint32_t actualCrc);
  bool calculateScores();
  bool startDiagnostics();
  void collectDiagnostics();
  void finish(SystemBenchmarkRunStatus status, const char* error);
  void initializeResult();
  uint32_t calculateHardwareCrc() const;
  uint32_t median(const uint32_t* values, size_t count) const;
  void markRemainingTests(SystemBenchmarkRunStatus status);

  static SystemBenchmarkDiagnosticStatus convertDiagnosticStatus(
      SystemBenchmarkDiagnostics::Status status);
};
