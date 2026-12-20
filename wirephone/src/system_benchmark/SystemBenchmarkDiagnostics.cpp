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

#include "SystemBenchmarkDiagnostics.h"

#include "../TFT_eSPI/TFT_eSPI.h"

#include <SD.h>
#include <SPIFFS.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

namespace {

const uint32_t SUPPORTED_MASK =
    SystemBenchmarkDiagnostics::DIAG_SPIFFS |
    SystemBenchmarkDiagnostics::DIAG_SD |
    SystemBenchmarkDiagnostics::DIAG_LCD_DMA |
    SystemBenchmarkDiagnostics::DIAG_NETWORK;

const char* const ERROR_CANCELLED = "CANCELLED";
const char* const ERROR_NOT_REQUESTED = "NOT_REQUESTED";
const char* const ERROR_NO_ENDPOINT = "NO_ENDPOINT";
const char* const ERROR_AUDIO_RESTORE = "UNSAFE_RESTORE";

} // namespace

SystemBenchmarkDiagnostics::SystemBenchmarkDiagnostics()
  : state(IDLE), frameBuffer(NULL), runTag(0), dmaIteration(0),
    dmaStartedUs(0), cancelRequested(false), resultReady(false)
{
  resetResult(0);
}

SystemBenchmarkDiagnostics::~SystemBenchmarkDiagnostics()
{
  const char* error = NULL;
  if (!dma.isWorkerStopped()) {
    dma.end(error);
  }
}

bool SystemBenchmarkDiagnostics::start(
    uint32_t mask, uint32_t tag, const uint8_t* stableFrameBuffer,
    const char*& error)
{
  if (isRunning()) {
    error = "DIAG_BUSY";
    return false;
  }
  if (resultReady) {
    error = "DIAG_RESULT_PENDING";
    return false;
  }
  if ((mask & ~SUPPORTED_MASK) != 0) {
    error = "DIAG_BAD_MASK";
    return false;
  }
  if ((mask & DIAG_LCD_DMA) != 0 && stableFrameBuffer == NULL) {
    error = "DIAG_NO_FRAME";
    return false;
  }

  resetResult(mask);
  frameBuffer = stableFrameBuffer;
  runTag = tag;
  dmaIteration = 0;
  dmaStartedUs = 0;
  cancelRequested = false;
  resultReady = false;

  uint64_t passiveStartedUs = esp_timer_get_time();
  result.telemetry.freeInternalBytes = heap_caps_get_free_size(
      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  result.telemetry.largestInternalBlockBytes =
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  result.telemetry.freePsramBytes = ESP.getFreePsram();
  result.telemetry.largestPsramBlockBytes = ESP.getMaxAllocPsram();
  result.telemetry.flashHz = ESP.getFlashChipSpeed();
  result.telemetry.displayHz = SPI_FREQUENCY;
  result.telemetry.resetReason = static_cast<uint32_t>(esp_reset_reason());

  ItemResult& passive = result.items[ITEM_PASSIVE_TELEMETRY];
  passive.status = PASS;
  passive.error = NULL;
  uint64_t freeBytes = static_cast<uint64_t>(
      result.telemetry.freeInternalBytes) + result.telemetry.freePsramBytes;
  passive.bytes = freeBytes > UINT32_MAX ? UINT32_MAX
                                         : static_cast<uint32_t>(freeBytes);
  passive.operations = 7;
  uint8_t serialized[sizeof(uint32_t) * 7];
  const uint32_t values[7] = {
    result.telemetry.freeInternalBytes,
    result.telemetry.largestInternalBlockBytes,
    result.telemetry.freePsramBytes,
    result.telemetry.largestPsramBlockBytes,
    result.telemetry.flashHz,
    result.telemetry.displayHz,
    result.telemetry.resetReason
  };
  for (uint8_t valueIndex = 0; valueIndex < 7; ++valueIndex) {
    for (uint8_t byteIndex = 0; byteIndex < 4; ++byteIndex) {
      serialized[valueIndex * 4u + byteIndex] =
          static_cast<uint8_t>(values[valueIndex] >> (byteIndex * 8u));
    }
  }
  passive.crc = crc32Finish(crc32Update(
      crc32Start(), serialized, sizeof(serialized)));
  passive.durationUs = saturatingDuration(
      static_cast<uint64_t>(esp_timer_get_time()) - passiveStartedUs);

  result.items[ITEM_NETWORK].status = SKIP;
  result.items[ITEM_NETWORK].error = (mask & DIAG_NETWORK) != 0
      ? ERROR_NO_ENDPOINT : ERROR_NOT_REQUESTED;
  if ((mask & DIAG_NETWORK) != 0) {
    result.completedMask |= DIAG_NETWORK;
  }
  result.items[ITEM_AUDIO].status = SKIP;
  result.items[ITEM_AUDIO].error = ERROR_AUDIO_RESTORE;

  if ((mask & DIAG_SPIFFS) != 0) {
    state = RUN_SPIFFS;
  } else if ((mask & DIAG_SD) != 0) {
    state = RUN_SD;
  } else if ((mask & DIAG_LCD_DMA) != 0) {
    state = DMA_BEGIN;
  } else {
    finish();
  }
  error = NULL;
  return true;
}

bool SystemBenchmarkDiagnostics::service()
{
  if (!isRunning()) {
    return false;
  }

  if (state == RUN_SPIFFS) {
    ItemResult& item = result.items[ITEM_SPIFFS];
    if (cancelRequested) {
      item.status = SKIP;
      item.error = ERROR_CANCELLED;
    } else {
      runScratch(false, item);
    }
    result.completedMask |= DIAG_SPIFFS;
    advanceAfterFilesystem();
    return true;
  }

  if (state == RUN_SD) {
    ItemResult& item = result.items[ITEM_SD];
    if (cancelRequested) {
      item.status = SKIP;
      item.error = ERROR_CANCELLED;
    } else {
      runScratch(true, item);
    }
    result.completedMask |= DIAG_SD;
    advanceAfterFilesystem();
    return true;
  }

  ItemResult& item = result.items[ITEM_LCD_DMA];
  if (state == DMA_BEGIN) {
    if (cancelRequested) {
      item.status = SKIP;
      item.error = ERROR_CANCELLED;
      finish();
      return true;
    }
    dmaStartedUs = esp_timer_get_time();
    const char* error = NULL;
    if (!dma.begin(error)) {
      item.durationUs = saturatingDuration(
          static_cast<uint64_t>(esp_timer_get_time()) - dmaStartedUs);
      item.status = dma.isSafe() ? DIAG_FAIL : UNSAFE;
      item.error = error != NULL ? error : "DMA_INIT";
      result.safeCleanup = dma.isSafe();
      if (result.safeCleanup) {
        finish();
      } else {
        state = CLEANUP_RETRY;
      }
      return true;
    }
    item.crc = crc32Finish(crc32Update(
        crc32Start(), frameBuffer, 240u * 320u * sizeof(uint16_t)));
    state = DMA_SUBMIT;
    return true;
  }

  if (state == DMA_SUBMIT) {
    if (cancelRequested) {
      state = DMA_END;
      return true;
    }
    const char* error = NULL;
    if (!dma.submit(frameBuffer, error)) {
      return finishDma(error != NULL ? error : "DMA_SUBMIT");
    }
    state = DMA_POLL;
    return true;
  }

  if (state == DMA_POLL) {
    bool completed = false;
    uint32_t durationUs = 0;
    const char* error = NULL;
    if (!dma.poll(completed, durationUs, error)) {
      return finishDma(error != NULL ? error : "DMA_POLL");
    }
    if (!completed) {
      return false;
    }

    if (dmaIteration >= DMA_WARMUPS) {
      item.durationUs = saturatingDuration(
          static_cast<uint64_t>(item.durationUs) + durationUs);
      item.bytes += 240u * 320u * sizeof(uint16_t);
      ++item.operations;
    }
    ++dmaIteration;
    if (dmaIteration >= DMA_WARMUPS + DMA_REPETITIONS ||
        cancelRequested) {
      state = DMA_END;
    } else {
      state = DMA_SUBMIT;
    }
    return true;
  }

  if (state == DMA_END || state == CLEANUP_RETRY) {
    return finishDma(NULL);
  }

  return false;
}

void SystemBenchmarkDiagnostics::cancel()
{
  if (isRunning()) {
    cancelRequested = true;
  }
}

bool SystemBenchmarkDiagnostics::isRunning() const
{
  return state != IDLE && state != FINISHED;
}

bool SystemBenchmarkDiagnostics::hasResult() const
{
  return resultReady;
}

bool SystemBenchmarkDiagnostics::ownsDisplay() const
{
  return state == DMA_BEGIN || state == DMA_SUBMIT || state == DMA_POLL ||
         state == DMA_END || state == CLEANUP_RETRY || dma.blocksDisplay();
}

bool SystemBenchmarkDiagnostics::isSafe() const
{
  return result.safeCleanup && dma.isSafe();
}

const SystemBenchmarkDiagnostics::Result&
SystemBenchmarkDiagnostics::getResult() const
{
  return result;
}

const SystemBenchmarkDiagnostics::PassiveTelemetry&
SystemBenchmarkDiagnostics::getTelemetry() const
{
  return result.telemetry;
}

void SystemBenchmarkDiagnostics::clearResult()
{
  if (!isRunning() && isSafe()) {
    resultReady = false;
    state = IDLE;
    resetResult(0);
  }
}

void SystemBenchmarkDiagnostics::resetResult(uint32_t mask)
{
  memset(&result, 0, sizeof(result));
  result.requestedMask = mask;
  result.safeCleanup = true;
  for (uint8_t index = 0; index < ITEM_COUNT; ++index) {
    result.items[index].status = NOT_RUN;
    result.items[index].error = ERROR_NOT_REQUESTED;
  }
}

void SystemBenchmarkDiagnostics::advanceAfterFilesystem()
{
  if ((result.requestedMask & DIAG_SD) != 0 &&
      (result.completedMask & DIAG_SD) == 0) {
    state = RUN_SD;
    return;
  }
  if ((result.requestedMask & DIAG_LCD_DMA) != 0) {
    state = DMA_BEGIN;
    return;
  }
  finish();
}

void SystemBenchmarkDiagnostics::finish()
{
  if ((result.requestedMask & DIAG_SPIFFS) == 0) {
    result.items[ITEM_SPIFFS].status = SKIP;
  }
  if ((result.requestedMask & DIAG_SD) == 0) {
    result.items[ITEM_SD].status = SKIP;
  }
  if ((result.requestedMask & DIAG_LCD_DMA) == 0) {
    result.items[ITEM_LCD_DMA].status = SKIP;
  }
  result.safeCleanup = result.safeCleanup && dma.isSafe();
  resultReady = true;
  state = FINISHED;
}

bool SystemBenchmarkDiagnostics::runScratch(bool sdCard, ItemResult& item)
{
  fs::FS& filesystem = sdCard ? static_cast<fs::FS&>(SD)
                              : static_cast<fs::FS&>(SPIFFS);
  if (sdCard && SD.cardType() == CARD_NONE) {
    item.status = SKIP;
    item.error = "NO_SD";
    return true;
  }

  uint64_t operationStartedUs = esp_timer_get_time();
  char path[32];
  snprintf(path, sizeof(path), "/sysbench-%08X.tmp",
           static_cast<unsigned>(runTag));
  if (!prepareScratch(filesystem, path, item)) {
    item.durationUs = saturatingDuration(
        static_cast<uint64_t>(esp_timer_get_time()) - operationStartedUs);
    return false;
  }

  uint32_t expectedCrc = crc32Start();
  uint64_t started = esp_timer_get_time();
  File file = filesystem.open(path, FILE_WRITE);
  if (!file) {
    item.status = DIAG_FAIL;
    item.error = "SCRATCH_CREATE";
    item.durationUs = saturatingDuration(
        static_cast<uint64_t>(esp_timer_get_time()) - operationStartedUs);
    return false;
  }
  size_t offset = 0;
  bool writeOk = true;
  while (offset < SCRATCH_BYTES) {
    size_t length = SCRATCH_BYTES - offset;
    if (length > sizeof(ioBuffer)) {
      length = sizeof(ioBuffer);
    }
    fillScratchBytes(offset, ioBuffer, length);
    expectedCrc = crc32Update(expectedCrc, ioBuffer, length);
    if (file.write(ioBuffer, length) != length) {
      writeOk = false;
      break;
    }
    offset += length;
  }
  file.flush();
  file.close();
  uint64_t writeDuration = static_cast<uint64_t>(esp_timer_get_time()) - started;
  if (!writeOk || offset != SCRATCH_BYTES) {
    item.status = DIAG_FAIL;
    item.error = "SCRATCH_WRITE";
  }

  uint32_t actualCrc = crc32Start();
  started = esp_timer_get_time();
  file = filesystem.open(path, FILE_READ);
  size_t readBytes = 0;
  bool readOk = static_cast<bool>(file);
  while (readOk && readBytes < SCRATCH_BYTES) {
    size_t length = SCRATCH_BYTES - readBytes;
    if (length > sizeof(ioBuffer)) {
      length = sizeof(ioBuffer);
    }
    int received = file.read(ioBuffer, length);
    if (received != static_cast<int>(length)) {
      readOk = false;
      break;
    }
    actualCrc = crc32Update(actualCrc, ioBuffer, length);
    readBytes += length;
  }
  if (file) {
    if (file.available()) {
      readOk = false;
    }
    file.close();
  }
  uint64_t readDuration = static_cast<uint64_t>(esp_timer_get_time()) - started;

  expectedCrc = crc32Finish(expectedCrc);
  actualCrc = crc32Finish(actualCrc);
  item.bytes = static_cast<uint32_t>(offset + readBytes);
  item.durationUs = saturatingDuration(writeDuration + readDuration);
  item.crc = actualCrc;
  item.operations = 2;
  if (item.status != DIAG_FAIL &&
      (!readOk || readBytes != SCRATCH_BYTES || actualCrc != expectedCrc)) {
    item.status = DIAG_FAIL;
    item.error = actualCrc != expectedCrc ? "SCRATCH_CRC" : "SCRATCH_READ";
  }
  if (item.status != DIAG_FAIL) {
    item.status = PASS;
    item.error = NULL;
  }

  if (!filesystem.remove(path)) {
    item.status = UNSAFE;
    item.error = "SCRATCH_DELETE";
    result.safeCleanup = false;
    return false;
  }
  return item.status == PASS;
}

bool SystemBenchmarkDiagnostics::prepareScratch(
    fs::FS& filesystem, const char* path, ItemResult& item)
{
  if (!filesystem.exists(path)) {
    return true;
  }

  uint8_t expected[16];
  uint8_t actual[16];
  fillScratchBytes(0, expected, sizeof(expected));
  File file = filesystem.open(path, FILE_READ);
  bool owned = file && file.read(actual, sizeof(actual)) == sizeof(actual) &&
               memcmp(expected, actual, sizeof(expected)) == 0;
  if (file) {
    file.close();
  }
  if (!owned) {
    item.status = DIAG_FAIL;
    item.error = "SCRATCH_CONFLICT";
    return false;
  }
  if (!filesystem.remove(path)) {
    item.status = UNSAFE;
    item.error = "ORPHAN_DELETE";
    result.safeCleanup = false;
    return false;
  }
  return true;
}

void SystemBenchmarkDiagnostics::fillScratchBytes(
    size_t offset, uint8_t* output, size_t length) const
{
  static const uint8_t MAGIC[12] = {
    'W', 'P', '-', 'S', 'Y', 'S', 'B', 'E', 'N', 'C', 'H', '1'
  };
  for (size_t index = 0; index < length; ++index) {
    size_t position = offset + index;
    if (position < sizeof(MAGIC)) {
      output[index] = MAGIC[position];
    } else if (position < 16) {
      output[index] = static_cast<uint8_t>(runTag >> ((position - 12) * 8));
    } else {
      uint32_t value = static_cast<uint32_t>(position) ^ runTag ^ 0x6D2B79F5u;
      value ^= value >> 16;
      value *= 0x7FEB352Du;
      value ^= value >> 15;
      value *= 0x846CA68Bu;
      value ^= value >> 16;
      output[index] = static_cast<uint8_t>(value);
    }
  }
}

bool SystemBenchmarkDiagnostics::finishDma(const char* operationError)
{
  ItemResult& item = result.items[ITEM_LCD_DMA];
  const char* cleanupError = NULL;
  bool completed = false;
  uint32_t durationUs = 0;
  bool ended = dma.end(cleanupError, &completed, &durationUs);
  if (completed && dmaIteration >= DMA_WARMUPS &&
      item.operations < DMA_REPETITIONS) {
    item.durationUs = saturatingDuration(
        static_cast<uint64_t>(item.durationUs) + durationUs);
    item.bytes += 240u * 320u * sizeof(uint16_t);
    ++item.operations;
  }

  if (!ended) {
    item.status = dma.isSafe() ? DIAG_FAIL : UNSAFE;
    item.error = cleanupError != NULL ? cleanupError :
                 (operationError != NULL ? operationError : "DMA_CLEANUP");
    result.safeCleanup = dma.isSafe();
    if (!result.safeCleanup && dma.canRetryCleanup()) {
      state = CLEANUP_RETRY;
      return true;
    }
    if (!result.safeCleanup) {
      if (item.durationUs == 0u && dmaStartedUs != 0u) {
        item.durationUs = saturatingDuration(
            static_cast<uint64_t>(esp_timer_get_time()) - dmaStartedUs);
      }
      result.completedMask |= DIAG_LCD_DMA;
      finish();
      return true;
    }
  } else if (operationError != NULL) {
    item.status = DIAG_FAIL;
    item.error = operationError;
  } else if (cancelRequested) {
    item.status = SKIP;
    item.error = ERROR_CANCELLED;
    item.bytes = 0u;
    item.durationUs = 0u;
    item.crc = 0u;
    item.operations = 0u;
  } else if (item.operations != DMA_REPETITIONS) {
    item.status = DIAG_FAIL;
    item.error = "DMA_COUNT";
  } else {
    item.status = PASS;
    item.error = NULL;
  }

  if ((item.status == DIAG_FAIL || item.status == UNSAFE) &&
      item.durationUs == 0u && dmaStartedUs != 0u) {
    item.durationUs = saturatingDuration(
        static_cast<uint64_t>(esp_timer_get_time()) - dmaStartedUs);
  }
  result.completedMask |= DIAG_LCD_DMA;
  finish();
  return true;
}

uint32_t SystemBenchmarkDiagnostics::crc32Start()
{
  return 0xFFFFFFFFu;
}

uint32_t SystemBenchmarkDiagnostics::crc32Update(
    uint32_t crc, const uint8_t* data, size_t length)
{
  for (size_t index = 0; index < length; ++index) {
    crc ^= data[index];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u &
            static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
    }
  }
  return crc;
}

uint32_t SystemBenchmarkDiagnostics::crc32Finish(uint32_t crc)
{
  return ~crc;
}

uint32_t SystemBenchmarkDiagnostics::saturatingDuration(uint64_t durationUs)
{
  if (durationUs == 0u) {
    return 1u;
  }
  return durationUs > UINT32_MAX ? UINT32_MAX
                                 : static_cast<uint32_t>(durationUs);
}
