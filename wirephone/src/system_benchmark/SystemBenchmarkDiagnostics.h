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

#include <Arduino.h>
#include <FS.h>

#include "../display/FullScreenDmaTransfer.h"

class SystemBenchmarkDiagnostics {
public:
  enum Mask : uint32_t {
    DIAG_SPIFFS = 1u << 0,
    DIAG_SD = 1u << 1,
    DIAG_LCD_DMA = 1u << 2,
    DIAG_NETWORK = 1u << 3
  };

  enum Status : uint8_t {
    NOT_RUN,
    PASS,
    SKIP,
    DIAG_FAIL,
    UNSAFE
  };

  enum ItemId : uint8_t {
    ITEM_PASSIVE_TELEMETRY,
    ITEM_SPIFFS,
    ITEM_SD,
    ITEM_LCD_DMA,
    ITEM_NETWORK,
    ITEM_AUDIO,
    ITEM_COUNT
  };

  struct PassiveTelemetry {
    uint32_t freeInternalBytes;
    uint32_t largestInternalBlockBytes;
    uint32_t freePsramBytes;
    uint32_t largestPsramBlockBytes;
    uint32_t flashHz;
    uint32_t displayHz;
    uint32_t resetReason;
  };

  struct ItemResult {
    Status status;
    const char* error;
    uint32_t bytes;
    uint32_t durationUs;
    uint32_t crc;
    uint16_t operations;
  };

  struct Result {
    uint32_t requestedMask;
    uint32_t completedMask;
    bool safeCleanup;
    PassiveTelemetry telemetry;
    ItemResult items[ITEM_COUNT];
  };

  SystemBenchmarkDiagnostics();
  ~SystemBenchmarkDiagnostics();

  bool start(uint32_t mask, uint32_t runTag,
             const uint8_t* stableFrameBuffer, const char*& error);
  bool service();
  void cancel();

  bool isRunning() const;
  bool hasResult() const;
  bool ownsDisplay() const;
  bool isSafe() const;
  const Result& getResult() const;
  const PassiveTelemetry& getTelemetry() const;
  void clearResult();

private:
  enum State : uint8_t {
    IDLE,
    RUN_SPIFFS,
    RUN_SD,
    DMA_BEGIN,
    DMA_SUBMIT,
    DMA_POLL,
    DMA_END,
    CLEANUP_RETRY,
    FINISHED
  };

  static const size_t SCRATCH_BYTES = 64u * 1024u;
  static const size_t IO_CHUNK_BYTES = 4096u;
  static const uint8_t DMA_WARMUPS = 1;
  static const uint8_t DMA_REPETITIONS = 9;

  State state;
  Result result;
  FullScreenDmaTransfer dma;
  const uint8_t* frameBuffer;
  uint32_t runTag;
  uint8_t ioBuffer[IO_CHUNK_BYTES] __attribute__((aligned(4)));
  uint8_t dmaIteration;
  uint64_t dmaStartedUs;
  bool cancelRequested;
  bool resultReady;

  void resetResult(uint32_t mask);
  void advanceAfterFilesystem();
  void finish();
  bool runScratch(bool sdCard, ItemResult& item);
  bool prepareScratch(fs::FS& filesystem, const char* path,
                      ItemResult& item);
  void fillScratchBytes(size_t offset, uint8_t* output, size_t length) const;
  bool finishDma(const char* operationError);

  static uint32_t crc32Start();
  static uint32_t crc32Update(uint32_t crc, const uint8_t* data,
                              size_t length);
  static uint32_t crc32Finish(uint32_t crc);
  static uint32_t saturatingDuration(uint64_t durationUs);
};
