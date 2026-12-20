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

#include "SystemBenchmarkEngine.h"

#include "SystemBenchmarkBuildIdentity.h"

#include "../../GUI.h"

#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_spi_flash.h>
extern "C" {
#include <esp_spiram.h>
}
#include <esp_timer.h>
#include <string.h>

namespace {

const uint32_t SUPPORTED_DIAGNOSTIC_MASK =
    SystemBenchmarkDiagnostics::DIAG_SPIFFS |
    SystemBenchmarkDiagnostics::DIAG_SD |
    SystemBenchmarkDiagnostics::DIAG_LCD_DMA |
    SystemBenchmarkDiagnostics::DIAG_NETWORK;

const uint32_t DUAL_WORKER_STACK_BYTES = 3072u;
const UBaseType_t DUAL_WORKER_PRIORITY = 2;
const TickType_t WORKER_RUN_TIMEOUT = pdMS_TO_TICKS(10000);
const TickType_t WORKER_STOP_TIMEOUT = pdMS_TO_TICKS(1000);

const size_t V1_PSRAM_CHIP_BYTES = 8u * 1024u * 1024u;
const uint32_t V1_PSRAM_FINGERPRINT_BYTES = 4193940u;

bool workerFaultLatched = false;

uint32_t v1PsramFingerprintBytes()
{
  size_t chipBytes = esp_spiram_get_size();
  // Arduino-ESP32 1.0.5 reports free + allocated bytes from the mapped
  // PSRAM heap. That value loses allocator-header bytes after block splits,
  // so preserve the frozen V1 identity by mapping the stable chip capacity to
  // the initial managed-heap value used during calibration.
  if (chipBytes == V1_PSRAM_CHIP_BYTES) {
    return V1_PSRAM_FINGERPRINT_BYTES;
  }
  return static_cast<uint32_t>(chipBytes);
}

uint32_t nextGraphicsValue(uint32_t& state)
{
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

uint16_t nonTransparentColor(uint16_t color, uint16_t background)
{
  return color == background ? static_cast<uint16_t>(color ^ 0xFFFFu) : color;
}

int32_t clampGraphicsCoordinate(int32_t value, int32_t minimum,
                                int32_t maximum)
{
  if (value < minimum) {
    return minimum;
  }
  return value > maximum ? maximum : value;
}

} // namespace

SystemBenchmarkEngine::SystemBenchmarkEngine(TFT_eSPI& display)
  : display(display), phase(IDLE), selectedProfile(STANDARD), pcm(NULL),
    encoded(NULL), decoded(NULL), flashBuffer(NULL), frameBuffer(NULL),
    testIndex(0), iteration(0), completedTests(0), requestedDiagnosticMask(0),
    appPartitionOffset(0), firstActualCrc(0), runStartedUs(0),
    runFinishedUs(0), errorText(NULL), cancelRequested(false),
    resultPending(false), resourcesAllocated(false)
{
  memset(&result, 0, sizeof(result));
  memset(&memory, 0, sizeof(memory));
  memset(&storagePlan, 0, sizeof(storagePlan));
  memset(workers, 0, sizeof(workers));
  memset(&g722Encoder, 0, sizeof(g722Encoder));
  memset(&g722Decoder, 0, sizeof(g722Decoder));
}

SystemBenchmarkEngine::~SystemBenchmarkEngine()
{
  cancelRequested = true;
  if (diagnostics.isRunning()) {
    diagnostics.cancel();
    uint32_t started = millis();
    while (diagnostics.isRunning() && millis() - started < 3000u) {
      diagnostics.service();
      delay(1);
    }
  }
  releaseResources();
}

bool SystemBenchmarkEngine::start(
    Profile profile, uint32_t diagnosticMask, const char*& error)
{
  if (isRunning()) {
    error = "SYSTEM_BENCH_BUSY";
    return false;
  }
  if (resultPending) {
    error = "SYSTEM_BENCH_RESULT_PENDING";
    return false;
  }
  if (workerFaultLatched) {
    error = "WORKER_FAULT_REBOOT";
    return false;
  }
  if ((diagnosticMask & ~SUPPORTED_DIAGNOSTIC_MASK) != 0u ||
      (profile == STANDARD && diagnosticMask != 0u)) {
    error = "SYSTEM_BENCH_BAD_MASK";
    return false;
  }

  selectedProfile = profile;
  requestedDiagnosticMask = diagnosticMask;
  cancelRequested = false;
  resultPending = false;
  resourcesAllocated = false;
  errorText = NULL;
  testIndex = 0;
  iteration = 0;
  completedTests = 0;
  firstActualCrc = 0;
  appPartitionOffset = 0;
  frameBuffer = NULL;
  runStartedUs = static_cast<uint64_t>(esp_timer_get_time());
  runFinishedUs = 0;
  initializeResult();
  result.hardwareCrc = calculateHardwareCrc();
  phase = PREFLIGHT;
  error = NULL;
  return true;
}

bool SystemBenchmarkEngine::service()
{
  if (!isRunning()) {
    return false;
  }

  if (phase == PREFLIGHT) {
    if (cancelRequested) {
      finish(SYSTEM_BENCHMARK_CANCELLED, "CANCELLED");
    } else if (!preflight()) {
      SystemBenchmarkRunStatus status = result.status == SYSTEM_BENCHMARK_FAIL
          ? SYSTEM_BENCHMARK_FAIL : SYSTEM_BENCHMARK_BLOCKED;
      finish(status, errorText != NULL ? errorText : "PREFLIGHT");
    } else {
      phase = ALLOCATE;
    }
    return true;
  }

  if (phase == ALLOCATE) {
    if (cancelRequested) {
      finish(SYSTEM_BENCHMARK_CANCELLED, "CANCELLED");
    } else if (!allocateResources()) {
      finish(SYSTEM_BENCHMARK_BLOCKED,
             errorText != NULL ? errorText : "ALLOCATE");
    } else {
      phase = RUN_TEST;
    }
    return true;
  }

  if (phase == RUN_TEST) {
    if (cancelRequested) {
      markRemainingTests(SYSTEM_BENCHMARK_CANCELLED);
      finish(SYSTEM_BENCHMARK_CANCELLED, "CANCELLED");
      return true;
    }
    if (testIndex >= SYSTEM_BENCHMARK_TEST_COUNT) {
      phase = SCORE;
      return true;
    }

    uint32_t durationUs = 0;
    uint32_t actualCrc = 0;
    if (!runOneIteration(durationUs, actualCrc) ||
        !finalizeTestIteration(durationUs, actualCrc)) {
      markRemainingTests(SYSTEM_BENCHMARK_FAIL);
      finish(SYSTEM_BENCHMARK_FAIL,
             errorText != NULL ? errorText : "TEST_RUNTIME");
    }
    return true;
  }

  if (phase == SCORE) {
    result.workCrc = systemBenchmarkWorkCrc(
        result.tests, SYSTEM_BENCHMARK_TEST_COUNT);
    if (result.workCrc == 0u) {
      finish(SYSTEM_BENCHMARK_FAIL, "WORK_CRC");
      return true;
    }
    if (!calculateScores()) {
      finish(SYSTEM_BENCHMARK_FAIL,
             errorText != NULL ? errorText : "SCORE");
      return true;
    }
    phase = selectedProfile == EXTENDED &&
            (result.status == SYSTEM_BENCHMARK_PASS ||
             result.status == SYSTEM_BENCHMARK_CALIBRATION)
        ? START_DIAGNOSTICS : CLEANUP;
    return true;
  }

  if (phase == START_DIAGNOSTICS) {
    if (cancelRequested) {
      finish(SYSTEM_BENCHMARK_CANCELLED, "CANCELLED");
    } else if (!startDiagnostics()) {
      finish(diagnostics.isSafe() ? SYSTEM_BENCHMARK_FAIL
                                  : SYSTEM_BENCHMARK_UNSAFE,
             errorText != NULL ? errorText : "DIAGNOSTICS_START");
    } else {
      phase = RUN_DIAGNOSTICS;
    }
    return true;
  }

  if (phase == RUN_DIAGNOSTICS) {
    if (cancelRequested) {
      diagnostics.cancel();
    }
    bool changed = diagnostics.service();
    if (diagnostics.hasResult()) {
      collectDiagnostics();
      phase = CLEANUP;
      return true;
    }
    return changed;
  }

  if (phase == CLEANUP) {
    SystemBenchmarkRunStatus status = result.status;
    if (cancelRequested) {
      status = SYSTEM_BENCHMARK_CANCELLED;
    }
    finish(status, errorText);
    return true;
  }

  return false;
}

void SystemBenchmarkEngine::cancel()
{
  if (isRunning()) {
    cancelRequested = true;
    if (diagnostics.isRunning()) {
      diagnostics.cancel();
    }
  }
}

void SystemBenchmarkEngine::clearResult()
{
  if (isRunning() || !isSafe()) {
    return;
  }
  if (diagnostics.hasResult()) {
    diagnostics.clearResult();
  }
  memset(&result, 0, sizeof(result));
  resultPending = false;
  phase = IDLE;
  errorText = NULL;
}

bool SystemBenchmarkEngine::isRunning() const
{
  return phase != IDLE && phase != RESULT;
}

bool SystemBenchmarkEngine::hasResult() const
{
  return resultPending;
}

bool SystemBenchmarkEngine::ownsDisplay() const
{
  if (diagnostics.ownsDisplay()) {
    return true;
  }
  if (phase != RUN_TEST || testIndex >= SYSTEM_BENCHMARK_TEST_COUNT) {
    return false;
  }
  SystemBenchmarkTestId id = SYSTEM_BENCHMARK_TESTS[testIndex].id;
  return id == SYSTEM_BENCHMARK_TEST_GRAPHICS_SCENES ||
         id == SYSTEM_BENCHMARK_TEST_DISPLAY_PUSH;
}

bool SystemBenchmarkEngine::allowsUiRedraw() const
{
  return !ownsDisplay();
}

bool SystemBenchmarkEngine::isSafe() const
{
  return !workerFaultLatched && result.safeCleanup && diagnostics.isSafe();
}

bool SystemBenchmarkEngine::isExtended() const
{
  return selectedProfile == EXTENDED;
}

bool SystemBenchmarkEngine::goldensFrozen() const
{
  return systemBenchmarkProfileAllowsOfficialPass();
}

bool SystemBenchmarkEngine::scoresAvailable() const
{
  return result.globalScore != 0u && result.safeCleanup &&
         result.status == SYSTEM_BENCHMARK_PASS;
}

SystemBenchmarkEngine::Phase SystemBenchmarkEngine::getPhase() const
{
  return phase;
}

uint8_t SystemBenchmarkEngine::currentTestIndex() const
{
  return testIndex;
}

uint8_t SystemBenchmarkEngine::completedTestCount() const
{
  return completedTests;
}

uint8_t SystemBenchmarkEngine::currentIteration() const
{
  return iteration;
}

bool SystemBenchmarkEngine::currentIterationIsWarmup() const
{
  return iteration < SYSTEM_BENCHMARK_WARMUP_COUNT;
}

const char* SystemBenchmarkEngine::currentTestName() const
{
  return testIndex < SYSTEM_BENCHMARK_TEST_COUNT
      ? SYSTEM_BENCHMARK_TESTS[testIndex].name : "Complete";
}

const char* SystemBenchmarkEngine::lastError() const
{
  return errorText;
}

uint32_t SystemBenchmarkEngine::diagnosticMask() const
{
  return requestedDiagnosticMask;
}

uint32_t SystemBenchmarkEngine::appOffset() const
{
  return appPartitionOffset;
}

uint64_t SystemBenchmarkEngine::totalDurationUs() const
{
  if (runStartedUs == 0u) {
    return 0u;
  }
  uint64_t end = runFinishedUs != 0u
      ? runFinishedUs : static_cast<uint64_t>(esp_timer_get_time());
  return end - runStartedUs;
}

const SystemBenchmarkRunResult& SystemBenchmarkEngine::getResult() const
{
  return result;
}

const SystemBenchmarkDiagnostics::PassiveTelemetry&
SystemBenchmarkEngine::getTelemetry() const
{
  return diagnostics.getTelemetry();
}

void SystemBenchmarkEngine::workerTask(void* argument)
{
  WorkerContext* worker = static_cast<WorkerContext*>(argument);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (worker->stop) {
      worker->task = NULL;
      xSemaphoreGive(worker->stopped);
      vTaskDelete(NULL);
      return;
    }
    systemBenchmarkRunDualIntWorker(&worker->work);
    xSemaphoreGive(worker->done);
  }
}

bool SystemBenchmarkEngine::preflight()
{
  if (systemBenchmarkCalculateStandardProfileCrc() !=
          SYSTEM_BENCHMARK_STANDARD_PROFILE.crc ||
      systemBenchmarkCalculateExtendedProfileCrc() !=
          SYSTEM_BENCHMARK_EXTENDED_PROFILE.crc) {
    result.status = SYSTEM_BENCHMARK_FAIL;
    errorText = "PROFILE_CRC";
    return false;
  }

  const SystemBenchmarkHardwareRequirements& required =
      SYSTEM_BENCHMARK_STANDARD_PROFILE.hardware;
  if (ESP.getCpuFreqMHz() != required.cpuMHz ||
      ESP.getChipCores() != required.coreCount ||
      (required.psramRequired &&
       (!esp_spiram_is_initialized() || esp_spiram_get_size() == 0u)) ||
      ESP.getFlashChipSpeed() != required.flashHz ||
      static_cast<uint8_t>(ESP.getFlashChipMode()) != required.flashMode ||
      SPI_FREQUENCY != required.tftSpiHz) {
    result.status = SYSTEM_BENCHMARK_BLOCKED;
    errorText = "HARDWARE_PROFILE";
    return false;
  }
  if (SYSTEM_BENCHMARK_STANDARD_PROFILE.freezeState ==
          SYSTEM_BENCHMARK_PROFILE_FROZEN) {
    bool supported = false;
    for (uint8_t index = 0;
         index < SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcCount;
         ++index) {
      supported = supported || result.hardwareCrc ==
          SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcs[index];
    }
    if (!supported) {
      result.status = SYSTEM_BENCHMARK_BLOCKED;
      errorText = "HARDWARE_CRC";
      return false;
    }
  }

  if (!display.isSprite()) {
    result.status = SYSTEM_BENCHMARK_BLOCKED;
    errorText = "DISPLAY_PROFILE";
    return false;
  }
  TFT_eSprite& sprite = static_cast<TFT_eSprite&>(display);
  if (!sprite.isCreated() || display.width() != required.frameWidth ||
      display.height() != required.frameHeight) {
    result.status = SYSTEM_BENCHMARK_BLOCKED;
    errorText = "DISPLAY_PROFILE";
    return false;
  }
  frameBuffer = static_cast<uint16_t*>(sprite.frameBuffer(1));
  if (frameBuffer == NULL) {
    result.status = SYSTEM_BENCHMARK_BLOCKED;
    errorText = "DISPLAY_BUFFER";
    return false;
  }

  const esp_partition_t* partition = esp_ota_get_running_partition();
  size_t physical = spi_flash_cache2phys(SYSTEM_BENCHMARK_STORAGE_BLOB);
  if (partition == NULL || physical == SPI_FLASH_CACHE2PHYS_FAIL ||
      physical > UINT32_MAX ||
      !systemBenchmarkMakeStorageReadPlan(
          static_cast<uint32_t>(physical), partition->address,
          partition->size, storagePlan)) {
    result.status = SYSTEM_BENCHMARK_BLOCKED;
    errorText = "FLASH_MAPPING";
    return false;
  }
  appPartitionOffset = partition->address;
  return true;
}

bool SystemBenchmarkEngine::allocateResources()
{
  const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  memory.internalBytes = SYSTEM_BENCHMARK_INTERNAL_BUFFER_BYTES;
  memory.psramBytes = SYSTEM_BENCHMARK_PSRAM_BUFFER_BYTES;
  memory.internalA = static_cast<uint8_t*>(heap_caps_malloc(
      memory.internalBytes, internalCaps));
  memory.internalB = static_cast<uint8_t*>(heap_caps_malloc(
      memory.internalBytes, internalCaps));
  memory.psramA = static_cast<uint8_t*>(heap_caps_malloc(
      memory.psramBytes, psramCaps));
  memory.psramB = static_cast<uint8_t*>(heap_caps_malloc(
      memory.psramBytes, psramCaps));
  pcm = static_cast<int16_t*>(heap_caps_malloc(
      SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES * sizeof(int16_t), psramCaps));
  encoded = static_cast<uint8_t*>(heap_caps_malloc(
      SYSTEM_BENCHMARK_G711_BYTES, psramCaps));
  decoded = static_cast<int16_t*>(heap_caps_malloc(
      SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES * sizeof(int16_t), psramCaps));
  flashBuffer = static_cast<uint8_t*>(heap_caps_malloc(
      SYSTEM_BENCHMARK_STORAGE_CHUNK_BYTES, internalCaps));
  resourcesAllocated = true;

  if (!systemBenchmarkValidateMemoryBuffers(memory) || pcm == NULL ||
      encoded == NULL || decoded == NULL || flashBuffer == NULL) {
    errorText = "BUFFER_ALLOCATION";
    releaseResources();
    return false;
  }

  systemBenchmarkGeneratePcm(pcm, SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES);
  for (uint8_t core = 0; core < 2; ++core) {
    workers[core] = static_cast<WorkerContext*>(heap_caps_calloc(
        1u, sizeof(WorkerContext), internalCaps));
    if (workers[core] == NULL) {
      errorText = "WORKER_CONTEXT";
      releaseResources();
      return false;
    }
    workers[core]->done = xSemaphoreCreateBinary();
    workers[core]->stopped = xSemaphoreCreateBinary();
    workers[core]->stop = false;
    workers[core]->work.complete = false;
    if (workers[core]->done == NULL || workers[core]->stopped == NULL) {
      errorText = "WORKER_SEMAPHORE";
      releaseResources();
      return false;
    }
    const char* name = core == 0 ? "sysbench-c0" : "sysbench-c1";
    if (xTaskCreatePinnedToCore(
            workerTask, name, DUAL_WORKER_STACK_BYTES, workers[core],
            DUAL_WORKER_PRIORITY, &workers[core]->task, core) != pdPASS) {
      workers[core]->task = NULL;
      errorText = "WORKER_TASK";
      releaseResources();
      return false;
    }
  }
  return true;
}

void SystemBenchmarkEngine::releaseResources()
{
  if (!resourcesAllocated) {
    return;
  }
  if (!stopWorkers()) {
    result.safeCleanup = false;
    return;
  }

  heap_caps_free(memory.internalA);
  heap_caps_free(memory.internalB);
  heap_caps_free(memory.psramA);
  heap_caps_free(memory.psramB);
  heap_caps_free(pcm);
  heap_caps_free(encoded);
  heap_caps_free(decoded);
  heap_caps_free(flashBuffer);
  memset(&memory, 0, sizeof(memory));
  pcm = NULL;
  encoded = NULL;
  decoded = NULL;
  flashBuffer = NULL;
  resourcesAllocated = false;
}

bool SystemBenchmarkEngine::stopWorkers()
{
  for (uint8_t core = 0; core < 2; ++core) {
    WorkerContext* worker = workers[core];
    if (worker != NULL && worker->task != NULL) {
      worker->stop = true;
      xTaskNotifyGive(worker->task);
    }
  }

  bool safe = true;
  for (uint8_t core = 0; core < 2; ++core) {
    WorkerContext* worker = workers[core];
    if (worker != NULL && worker->task != NULL &&
        (worker->stopped == NULL ||
         xSemaphoreTake(worker->stopped, WORKER_STOP_TIMEOUT) != pdTRUE)) {
      safe = false;
    }
  }
  if (!safe) {
    workerFaultLatched = true;
    errorText = "WORKER_STOP_REBOOT";
    return false;
  }

  for (uint8_t core = 0; core < 2; ++core) {
    WorkerContext* worker = workers[core];
    if (worker == NULL) {
      continue;
    }
    if (worker->done != NULL) {
      vSemaphoreDelete(worker->done);
    }
    if (worker->stopped != NULL) {
      vSemaphoreDelete(worker->stopped);
    }
    heap_caps_free(worker);
    workers[core] = NULL;
  }
  return true;
}

bool SystemBenchmarkEngine::runOneIteration(
    uint32_t& durationUs, uint32_t& actualCrc)
{
  const SystemBenchmarkTestId id = SYSTEM_BENCHMARK_TESTS[testIndex].id;
  uint64_t started = 0;
  uint64_t elapsed = 0;

  switch (id) {
    case SYSTEM_BENCHMARK_TEST_CPU_INT_MIX: {
      started = static_cast<uint64_t>(esp_timer_get_time());
      SystemBenchmarkIntMixResult output = systemBenchmarkRunIntMix(
          SYSTEM_BENCHMARK_INT_SEED, SYSTEM_BENCHMARK_INT_ITERATIONS);
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      actualCrc = systemBenchmarkCrcIntMixResult(output);
      break;
    }
    case SYSTEM_BENCHMARK_TEST_CPU_Q16_FIR: {
      started = static_cast<uint64_t>(esp_timer_get_time());
      SystemBenchmarkQ16FirResult output = systemBenchmarkRunQ16Fir();
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      actualCrc = systemBenchmarkCrcQ16FirResult(output);
      break;
    }
    case SYSTEM_BENCHMARK_TEST_CPU_FLOAT_POLY: {
      started = static_cast<uint64_t>(esp_timer_get_time());
      SystemBenchmarkFloatPolyResult output = systemBenchmarkRunFloatPoly();
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      actualCrc = systemBenchmarkCrcFloatPolyResult(output);
      break;
    }
    case SYSTEM_BENCHMARK_TEST_CPU_DOUBLE_POLY: {
      started = static_cast<uint64_t>(esp_timer_get_time());
      SystemBenchmarkDoublePolyResult output = systemBenchmarkRunDoublePoly();
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      actualCrc = systemBenchmarkCrcDoublePolyResult(output);
      break;
    }
    case SYSTEM_BENCHMARK_TEST_CPU_DUAL_INT_MIX: {
      started = static_cast<uint64_t>(esp_timer_get_time());
      if (!runDualInt()) {
        return false;
      }
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      SystemBenchmarkDualIntResult output = systemBenchmarkCombineDualInt(
          workers[0]->work, workers[1]->work);
      actualCrc = systemBenchmarkCrcDualIntResult(output);
      break;
    }

    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_SEQUENTIAL:
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_MEMCPY:
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_SEQUENTIAL:
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_MEMCPY:
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_TO_PSRAM:
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_TO_INTERNAL: {
      if (!systemBenchmarkPrepareMemoryTest(id, memory)) {
        errorText = "MEMORY_PREPARE";
        return false;
      }
      uint32_t sink = 0;
      started = static_cast<uint64_t>(esp_timer_get_time());
      bool ok = systemBenchmarkRunMemoryTest(
          id, memory, SYSTEM_BENCHMARK_TESTS[testIndex].workloadUnits, sink);
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      if (!ok) {
        errorText = "MEMORY_KERNEL";
        return false;
      }
      actualCrc = systemBenchmarkCrcMemoryResult(id, memory, sink);
      break;
    }

    case SYSTEM_BENCHMARK_TEST_CODEC_MULAW:
    case SYSTEM_BENCHMARK_TEST_CODEC_ALAW: {
      SystemBenchmarkCodecResult output = { 0, 0 };
      started = static_cast<uint64_t>(esp_timer_get_time());
      bool ok = systemBenchmarkRunG711(
          id, pcm, SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES,
          encoded, SYSTEM_BENCHMARK_G711_BYTES,
          decoded, SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES, output);
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      if (!ok) {
        errorText = "G711_KERNEL";
        return false;
      }
      actualCrc = systemBenchmarkCrcCodecResult(encoded, decoded, output);
      break;
    }

    case SYSTEM_BENCHMARK_TEST_CODEC_G722: {
      SystemBenchmarkCodecResult output = { 0, 0 };
      systemBenchmarkResetG722States(g722Encoder, g722Decoder);
      started = static_cast<uint64_t>(esp_timer_get_time());
      bool ok = systemBenchmarkRunG722(
          g722Encoder, g722Decoder, pcm,
          SYSTEM_BENCHMARK_TESTS[testIndex].workloadUnits,
          encoded, SYSTEM_BENCHMARK_G711_BYTES,
          decoded, SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES, output);
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      if (!ok) {
        errorText = "G722_KERNEL";
        return false;
      }
      actualCrc = systemBenchmarkCrcCodecResult(encoded, decoded, output);
      break;
    }

    case SYSTEM_BENCHMARK_TEST_GRAPHICS_SCENES:
      started = static_cast<uint64_t>(esp_timer_get_time());
      if (!renderGraphicsScenes()) {
        errorText = "GRAPHICS_RENDER";
        return false;
      }
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      actualCrc = systemBenchmarkCrcRgb565Frame(
          frameBuffer,
          static_cast<size_t>(SYSTEM_BENCHMARK_FRAME_WIDTH) *
              SYSTEM_BENCHMARK_FRAME_HEIGHT);
      break;

    case SYSTEM_BENCHMARK_TEST_DISPLAY_PUSH: {
      TFT_eSprite& sprite = static_cast<TFT_eSprite&>(display);
      started = static_cast<uint64_t>(esp_timer_get_time());
      sprite.pushSprite(0, 0);
      elapsed = static_cast<uint64_t>(esp_timer_get_time()) - started;
      if (!systemBenchmarkDisplayTransferCompleted(
              SYSTEM_BENCHMARK_FRAME_BYTES)) {
        errorText = "DISPLAY_INCOMPLETE";
        return false;
      }
      SystemBenchmarkCrc32 crc;
      crc.addU32(systemBenchmarkCrcRgb565Frame(
          frameBuffer,
          static_cast<size_t>(SYSTEM_BENCHMARK_FRAME_WIDTH) *
              SYSTEM_BENCHMARK_FRAME_HEIGHT));
      crc.addU32(SYSTEM_BENCHMARK_FRAME_BYTES);
      actualCrc = crc.finish();
      break;
    }

    case SYSTEM_BENCHMARK_TEST_STORAGE_FLASH_READ: {
      SystemBenchmarkCrc32 crc;
      elapsed = 0u;
      for (uint32_t repetition = 0;
           repetition < storagePlan.repetitions; ++repetition) {
        for (uint32_t offset = 0; offset < storagePlan.blobBytes;
             offset += storagePlan.chunkBytes) {
          started = static_cast<uint64_t>(esp_timer_get_time());
          esp_err_t readStatus = spi_flash_read(
              storagePlan.flashAddress + offset,
              flashBuffer, storagePlan.chunkBytes);
          elapsed += static_cast<uint64_t>(esp_timer_get_time()) - started;
          if (readStatus != ESP_OK) {
            errorText = "FLASH_READ";
            return false;
          }
          crc.addBytes(flashBuffer, storagePlan.chunkBytes);
        }
      }
      actualCrc = crc.finish();
      break;
    }

    default:
      errorText = "UNKNOWN_TEST";
      return false;
  }

  if (elapsed == 0u || elapsed > UINT32_MAX || actualCrc == 0u) {
    errorText = elapsed == 0u || elapsed > UINT32_MAX
        ? "DURATION_RANGE" : "OUTPUT_CRC_ZERO";
    return false;
  }
  durationUs = static_cast<uint32_t>(elapsed);
  return true;
}

bool SystemBenchmarkEngine::runDualInt()
{
  for (uint8_t core = 0; core < 2; ++core) {
    WorkerContext* worker = workers[core];
    if (worker == NULL || worker->task == NULL || worker->done == NULL) {
      errorText = "WORKER_MISSING";
      return false;
    }
    while (xSemaphoreTake(worker->done, 0) == pdTRUE) {
    }
    worker->work.seed = core == 0
        ? SYSTEM_BENCHMARK_DUAL_CORE0_SEED
        : SYSTEM_BENCHMARK_DUAL_CORE1_SEED;
    worker->work.iterations = SYSTEM_BENCHMARK_DUAL_ITERATIONS_PER_CORE;
    worker->work.complete = false;
    xTaskNotifyGive(worker->task);
  }
  for (uint8_t core = 0; core < 2; ++core) {
    WorkerContext* worker = workers[core];
    if (xSemaphoreTake(worker->done, WORKER_RUN_TIMEOUT) != pdTRUE) {
      errorText = "WORKER_RUN_TIMEOUT";
      return false;
    }
    if (!worker->work.complete) {
      errorText = "WORKER_RESULT";
      return false;
    }
  }
  return true;
}

bool SystemBenchmarkEngine::renderGraphicsScenes()
{
  TFT_eSprite& sprite = static_cast<TFT_eSprite&>(display);
  const int32_t maxX =
      SYSTEM_BENCHMARK_STANDARD_PROFILE.hardware.frameWidth - 1;
  const int32_t maxY =
      SYSTEM_BENCHMARK_STANDARD_PROFILE.hardware.frameHeight - 1;
  sprite.setTextFont(1);
  sprite.setTextSize(1);
  sprite.setTextWrap(false, false);
  sprite.setTextDatum(TL_DATUM);
  sprite.setTextPadding(0);

  for (uint8_t sceneIndex = 0;
       sceneIndex < SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT; ++sceneIndex) {
    SystemBenchmarkGraphicsSceneContract contract;
    if (!systemBenchmarkGetGraphicsSceneContract(sceneIndex, contract)) {
      return false;
    }
    uint32_t state = contract.seed;
    uint16_t foreground = nonTransparentColor(
        contract.foreground, contract.background);
    uint16_t accent = nonTransparentColor(contract.accent,
                                           contract.background);
    sprite.fillScreen(contract.background);

    for (uint8_t primitive = 0;
         primitive < SYSTEM_BENCHMARK_GRAPHICS_PRIMITIVE_COUNT; ++primitive) {
      int32_t x0 = static_cast<int32_t>(nextGraphicsValue(state) %
                                       SYSTEM_BENCHMARK_GRAPHICS_X_MODULUS) -
                   SYSTEM_BENCHMARK_GRAPHICS_X_BIAS;
      int32_t y0 = static_cast<int32_t>(nextGraphicsValue(state) %
                                       SYSTEM_BENCHMARK_GRAPHICS_Y_MODULUS) -
                   SYSTEM_BENCHMARK_GRAPHICS_Y_BIAS;
      int32_t x1 = static_cast<int32_t>(nextGraphicsValue(state) %
                                       SYSTEM_BENCHMARK_GRAPHICS_X_MODULUS) -
                   SYSTEM_BENCHMARK_GRAPHICS_X_BIAS;
      int32_t y1 = static_cast<int32_t>(nextGraphicsValue(state) %
                                       SYSTEM_BENCHMARK_GRAPHICS_Y_MODULUS) -
                   SYSTEM_BENCHMARK_GRAPHICS_Y_BIAS;
      x0 = clampGraphicsCoordinate(x0, 0, maxX);
      y0 = clampGraphicsCoordinate(y0, 0, maxY);
      x1 = clampGraphicsCoordinate(x1, 0, maxX);
      y1 = clampGraphicsCoordinate(y1, 0, maxY);
      uint16_t color = primitive & 1u ? foreground : accent;
      switch ((contract.primitiveVariant + primitive) & 3u) {
        case 0:
          sprite.drawLine(x0, y0, x1, y1, color);
          break;
        case 1: {
          int32_t width = SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_MIN +
              static_cast<int32_t>(nextGraphicsValue(state) %
                                   SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_SPAN);
          int32_t height = SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_MIN +
              static_cast<int32_t>(nextGraphicsValue(state) %
                                   SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_SPAN);
          if (primitive & 2u) {
            sprite.fillRect(x0, y0, width, height, color);
          } else {
            sprite.drawRect(x0, y0, width, height, color);
          }
          break;
        }
        case 2: {
          int32_t radius = SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_MIN +
              static_cast<int32_t>(nextGraphicsValue(state) %
                                   SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_SPAN);
          x0 = clampGraphicsCoordinate(x0, radius, maxX - radius);
          y0 = clampGraphicsCoordinate(y0, radius, maxY - radius);
          if (primitive & 2u) {
            sprite.fillCircle(x0, y0, radius, color);
          } else {
            sprite.drawCircle(x0, y0, radius, color);
          }
          break;
        }
        default: {
          int32_t x2 = static_cast<int32_t>(nextGraphicsValue(state) %
                                           SYSTEM_BENCHMARK_GRAPHICS_X_MODULUS) -
                       SYSTEM_BENCHMARK_GRAPHICS_X_BIAS;
          int32_t y2 = static_cast<int32_t>(nextGraphicsValue(state) %
                                           SYSTEM_BENCHMARK_GRAPHICS_Y_MODULUS) -
                       SYSTEM_BENCHMARK_GRAPHICS_Y_BIAS;
          x2 = clampGraphicsCoordinate(x2, 0, maxX);
          y2 = clampGraphicsCoordinate(y2, 0, maxY);
          if (primitive & 2u) {
            sprite.fillTriangle(x0, y0, x1, y1, x2, y2, color);
          } else {
            sprite.drawTriangle(x0, y0, x1, y1, x2, y2, color);
          }
          break;
        }
      }
    }
    sprite.setTextColor(foreground, contract.background);
    sprite.drawString(SYSTEM_BENCHMARK_GRAPHICS_LABEL, 4, 4, 1);
  }
  return true;
}

bool SystemBenchmarkEngine::finalizeTestIteration(
    uint32_t durationUs, uint32_t actualCrc)
{
  SystemBenchmarkTestResult& test = result.tests[testIndex];
  if (iteration == 0u) {
    firstActualCrc = actualCrc;
  } else if (actualCrc != firstActualCrc) {
    errorText = "NONDETERMINISTIC_OUTPUT";
    return false;
  }
  test.actualCrc = actualCrc;

  if (iteration >= SYSTEM_BENCHMARK_WARMUP_COUNT) {
    uint8_t measured = iteration - SYSTEM_BENCHMARK_WARMUP_COUNT;
    if (measured >= SYSTEM_BENCHMARK_REPETITION_COUNT) {
      errorText = "REPETITION_RANGE";
      return false;
    }
    test.durationsUs[measured] = durationUs;
  }
  ++iteration;

  const uint8_t totalIterations = SYSTEM_BENCHMARK_WARMUP_COUNT +
                                  SYSTEM_BENCHMARK_REPETITION_COUNT;
  if (iteration < totalIterations) {
    return true;
  }

  test.medianUs = median(test.durationsUs,
                         SYSTEM_BENCHMARK_REPETITION_COUNT);
  if (test.medianUs == 0u) {
    errorText = "MEDIAN_ZERO";
    return false;
  }
  if (SYSTEM_BENCHMARK_TESTS[testIndex].goldenState ==
          SYSTEM_BENCHMARK_GOLDEN_FROZEN &&
      test.actualCrc != test.expectedCrc) {
    result.firstFailure.testId = test.testId;
    result.firstFailure.expectedCrc = test.expectedCrc;
    result.firstFailure.actualCrc = test.actualCrc;
    test.status = SYSTEM_BENCHMARK_INVALID;
    ++completedTests;
    ++testIndex;
    result.workCrc = systemBenchmarkWorkCrc(
        result.tests, completedTests);
    markRemainingTests(SYSTEM_BENCHMARK_INVALID);
    finish(SYSTEM_BENCHMARK_INVALID, "GOLDEN_CRC");
    return true;
  }

  test.status = SYSTEM_BENCHMARK_PASS;
  ++completedTests;
  ++testIndex;
  iteration = 0;
  firstActualCrc = 0;
  return true;
}

bool SystemBenchmarkEngine::calculateScores()
{
  if (!systemBenchmarkProfileAllowsOfficialPass()) {
    result.status = SYSTEM_BENCHMARK_CALIBRATION;
    for (uint8_t domain = 0;
         domain < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++domain) {
      result.domains[domain].status = SYSTEM_BENCHMARK_CALIBRATION;
      result.domains[domain].score = 0;
    }
    return true;
  }

  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {
    if (!systemBenchmarkIndividualScore(
            SYSTEM_BENCHMARK_TESTS[index].referenceTimeUs,
            result.tests[index].medianUs, result.tests[index].score)) {
      errorText = "SUBTEST_SCORE";
      return false;
    }
  }

  uint32_t domainScores[SYSTEM_BENCHMARK_DOMAIN_COUNT];
  for (uint8_t domainIndex = 0;
       domainIndex < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++domainIndex) {
    const SystemBenchmarkDomainDescriptor& descriptor =
        SYSTEM_BENCHMARK_DOMAINS[domainIndex];
    uint32_t scores[SYSTEM_BENCHMARK_MAX_DOMAIN_TESTS];
    if (descriptor.testCount == 0u ||
        descriptor.testCount > SYSTEM_BENCHMARK_MAX_DOMAIN_TESTS ||
        descriptor.firstTestIndex + descriptor.testCount >
            SYSTEM_BENCHMARK_TEST_COUNT) {
      errorText = "DOMAIN_DESCRIPTOR";
      return false;
    }
    for (uint8_t item = 0; item < descriptor.testCount; ++item) {
      scores[item] = result.tests[descriptor.firstTestIndex + item].score;
    }
    uint32_t score = 0;
    if (!systemBenchmarkGeometricMean(scores, descriptor.testCount, score)) {
      errorText = "DOMAIN_SCORE";
      return false;
    }
    result.domains[domainIndex].status = SYSTEM_BENCHMARK_PASS;
    result.domains[domainIndex].score = score;
    domainScores[domainIndex] = score;
  }

  if (!systemBenchmarkGeometricMean(
          domainScores, SYSTEM_BENCHMARK_DOMAIN_COUNT,
          result.globalScore)) {
    errorText = "GLOBAL_SCORE";
    return false;
  }
  result.status = SYSTEM_BENCHMARK_PASS;
  return true;
}

bool SystemBenchmarkEngine::startDiagnostics()
{
  releaseResources();
  if (resourcesAllocated || !result.safeCleanup) {
    if (errorText == NULL) {
      errorText = "DIAGNOSTIC_RESOURCE_CLEANUP";
    }
    return false;
  }

  const char* error = NULL;
  uint32_t tag = static_cast<uint32_t>(runStartedUs) ^ result.hardwareCrc;
  if (!diagnostics.start(requestedDiagnosticMask, tag,
                         reinterpret_cast<const uint8_t*>(frameBuffer), error)) {
    errorText = error != NULL ? error : "DIAGNOSTICS_START";
    return false;
  }
  return true;
}

void SystemBenchmarkEngine::collectDiagnostics()
{
  const SystemBenchmarkDiagnostics::Result& source = diagnostics.getResult();
  static const SystemBenchmarkDiagnosticId IDS[SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT] = {
    SYSTEM_BENCHMARK_DIAGNOSTIC_PASSIVE_TELEMETRY,
    SYSTEM_BENCHMARK_DIAGNOSTIC_SPIFFS_SCRATCH,
    SYSTEM_BENCHMARK_DIAGNOSTIC_SD_SCRATCH,
    SYSTEM_BENCHMARK_DIAGNOSTIC_RAW_VSPI_LCD_DMA,
    SYSTEM_BENCHMARK_DIAGNOSTIC_WIFI_FRAMED_ECHO,
    SYSTEM_BENCHMARK_DIAGNOSTIC_AUDIO_SKIP_UNSAFE_RESTORE
  };
  static_assert(SystemBenchmarkDiagnostics::ITEM_COUNT ==
                    SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT,
                "diagnostic order must match SYSEXT240V1");

  bool anyFailure = false;
  bool anyUnsafe = false;
  result.extended.diagnosticCount = SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT;
  result.extended.safeCleanup = source.safeCleanup;
  for (uint8_t index = 0;
       index < SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT; ++index) {
    SystemBenchmarkDiagnosticResult& target =
        result.extended.diagnostics[index];
    target.diagnosticId = IDS[index];
    target.status = convertDiagnosticStatus(source.items[index].status);
    target.bytes = source.items[index].bytes;
    target.durationUs = source.items[index].durationUs;
    target.error = source.items[index].error;
    anyFailure = anyFailure ||
        target.status == SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL;
    anyUnsafe = anyUnsafe ||
        target.status == SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE;
  }
  result.extended.status = anyUnsafe
      ? SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE
      : (anyFailure ? SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL
                    : SYSTEM_BENCHMARK_DIAGNOSTIC_PASS);
  result.safeCleanup = result.safeCleanup && source.safeCleanup;
  if (anyUnsafe || !source.safeCleanup) {
    result.status = SYSTEM_BENCHMARK_UNSAFE;
    errorText = "DIAGNOSTIC_CLEANUP";
  }
}

void SystemBenchmarkEngine::finish(
    SystemBenchmarkRunStatus status, const char* error)
{
  if (phase == RESULT) {
    return;
  }
  errorText = error;
  releaseResources();
  if (!result.safeCleanup || !diagnostics.isSafe()) {
    status = SYSTEM_BENCHMARK_UNSAFE;
  }
  result.status = status;
  result.safeCleanup = result.safeCleanup && diagnostics.isSafe();
  runFinishedUs = static_cast<uint64_t>(esp_timer_get_time());
  phase = RESULT;
  resultPending = true;
}

void SystemBenchmarkEngine::initializeResult()
{
  memset(&result, 0, sizeof(result));
  result.status = SYSTEM_BENCHMARK_RUNNING;
  result.safeCleanup = true;
  strncpy(result.profileId, SYSTEM_BENCHMARK_STANDARD_PROFILE.id,
          sizeof(result.profileId) - 1u);
  strncpy(result.buildId, SYSTEM_BENCHMARK_BUILD_ID,
          sizeof(result.buildId) - 1u);
  result.profileCrc = SYSTEM_BENCHMARK_STANDARD_PROFILE.crc;
  result.extended.status = SYSTEM_BENCHMARK_DIAGNOSTIC_NOT_RUN;
  result.extended.safeCleanup = true;
  result.extended.diagnosticCount = selectedProfile == EXTENDED
      ? SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT : 0;

  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {
    result.tests[index].testId = SYSTEM_BENCHMARK_TESTS[index].id;
    result.tests[index].status = SYSTEM_BENCHMARK_NOT_RUN;
    result.tests[index].workloadUnits =
        SYSTEM_BENCHMARK_TESTS[index].workloadUnits;
    result.tests[index].expectedCrc =
        SYSTEM_BENCHMARK_TESTS[index].expectedCrc;
  }
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++index) {
    result.domains[index].domainId = SYSTEM_BENCHMARK_DOMAINS[index].id;
    result.domains[index].status = SYSTEM_BENCHMARK_NOT_RUN;
    result.domains[index].testCount = SYSTEM_BENCHMARK_DOMAINS[index].testCount;
  }
}

uint32_t SystemBenchmarkEngine::calculateHardwareCrc() const
{
  SystemBenchmarkCrc32 crc;
  crc.addU32(0x45535032u); // "ESP2", the V1 ESP32 family tag.
  crc.addU8(ESP.getChipRevision());
  crc.addU8(ESP.getChipCores());
  crc.addU32(ESP.getCpuFreqMHz());
  crc.addU32(ESP.getFlashChipSize());
  crc.addU32(ESP.getFlashChipSpeed());
  crc.addU8(static_cast<uint8_t>(ESP.getFlashChipMode()));
  crc.addU32(v1PsramFingerprintBytes());
  crc.addU16(SYSTEM_BENCHMARK_FRAME_WIDTH);
  crc.addU16(SYSTEM_BENCHMARK_FRAME_HEIGHT);
  crc.addU8(16u);
  crc.addU32(SPI_FREQUENCY);
  return crc.finish();
}

uint32_t SystemBenchmarkEngine::median(
    const uint32_t* values, size_t count) const
{
  if (values == NULL || count != SYSTEM_BENCHMARK_REPETITION_COUNT) {
    return 0u;
  }
  uint32_t sorted[SYSTEM_BENCHMARK_REPETITION_COUNT];
  memcpy(sorted, values, sizeof(sorted));
  for (size_t index = 1; index < count; ++index) {
    uint32_t value = sorted[index];
    size_t position = index;
    while (position > 0u && sorted[position - 1u] > value) {
      sorted[position] = sorted[position - 1u];
      --position;
    }
    sorted[position] = value;
  }
  return sorted[count / 2u];
}

void SystemBenchmarkEngine::markRemainingTests(
    SystemBenchmarkRunStatus status)
{
  for (uint8_t index = testIndex;
       index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {
    if (result.tests[index].status == SYSTEM_BENCHMARK_NOT_RUN) {
      result.tests[index].status = status;
    }
  }
  for (uint8_t index = 0;
       index < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++index) {
    if (result.domains[index].status == SYSTEM_BENCHMARK_NOT_RUN) {
      result.domains[index].status = status;
    }
  }
}

SystemBenchmarkDiagnosticStatus SystemBenchmarkEngine::convertDiagnosticStatus(
    SystemBenchmarkDiagnostics::Status status)
{
  switch (status) {
    case SystemBenchmarkDiagnostics::PASS:
      return SYSTEM_BENCHMARK_DIAGNOSTIC_PASS;
    case SystemBenchmarkDiagnostics::SKIP:
      return SYSTEM_BENCHMARK_DIAGNOSTIC_SKIP;
    case SystemBenchmarkDiagnostics::DIAG_FAIL:
      return SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL;
    case SystemBenchmarkDiagnostics::UNSAFE:
      return SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE;
    default:
      return SYSTEM_BENCHMARK_DIAGNOSTIC_NOT_RUN;
  }
}
