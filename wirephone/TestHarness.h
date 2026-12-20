/*
Copyright © 2019, 2020, 2021, 2022 HackEDA, Inc.
Licensed under the WiPhone Public License v.1.0 (the "License"); you
may not use this file except in compliance with the License. You may
obtain a copy of the License at
https://wiphone.io/WiPhone_Public_License_v1.0.txt.
*/

#ifndef _WIPHONE_TEST_HARNESS_H_
#define _WIPHONE_TEST_HARNESS_H_

#include "config.h"

#ifdef WIPHONE_TEST_HARNESS

#include <Arduino.h>
#include "src/ringbuff.h"
#ifdef BUILD_GAMES
#include "src/gravity_defied/benchmark/GravityBenchmark.h"
#endif

class GUI;
struct SystemBenchmarkRunResult;

class WiPhoneTestHarness {
public:
  WiPhoneTestHarness();
  ~WiPhoneTestHarness();

  void begin();
  void poll(GUI& gui, RingBuffer<char>& keypadBuffer);
  bool isBenchmarkExclusive() const;
  void serviceBenchmark(GUI& gui, RingBuffer<char>& keypadBuffer);
  uint32_t heldKeys() const {
    return heldMask;
  }

private:
  static const size_t LINE_CAPACITY = 160;
  static const size_t TX_CAPACITY = 896;
  static const uint16_t TILE_SIZE = 16;
  static const size_t TILE_BYTES = TILE_SIZE * TILE_SIZE * sizeof(uint16_t);
  static const size_t MAX_FRAME_BYTES = 240u * 320u * sizeof(uint16_t);

  enum ReportFormatStatus : uint8_t {
    REPORT_FORMAT_OK,
    REPORT_FORMAT_OVERFLOW,
    REPORT_FORMAT_INVALID
  };

  char line[LINE_CAPACITY];
  size_t lineLength;
  bool droppingLine;

  char tx[TX_CAPACITY];
  uint8_t tile[TILE_BYTES];
  uint8_t* frame;
  uint16_t frameWidth;
  uint16_t frameHeight;
  uint16_t tilesAcross;
  uint16_t tilesDown;
  uint16_t nextTile;
  uint32_t frameNumber;
  uint32_t frameCrc;
  uint32_t responseSequence;
  uint32_t heldMask;
  bool sendingFrame;
  uint32_t systemBenchmarkSequence;
  uint32_t systemBenchmarkMask;
  bool systemBenchmarkActive;
  bool systemBenchmarkExtended;
#ifdef BUILD_GAMES
  GravityBenchmark benchmark;
  uint32_t benchmarkSequence;
  uint32_t gameFpsSequence;
  bool gameFpsActive;
#endif

  void pollInput(GUI& gui, RingBuffer<char>& keypadBuffer);
  void serviceGameFps(GUI& gui);
  void serviceSystemBenchmark(GUI& gui, RingBuffer<char>& keypadBuffer);
  ReportFormatStatus formatSystemBenchmarkReport(
      GUI& gui, const SystemBenchmarkRunResult& run, uint64_t totalUs);
  void resetQueuedInput(RingBuffer<char>& keypadBuffer);
  void processLine(GUI& gui, RingBuffer<char>& keypadBuffer);
  void processKey(uint32_t sequence, const char* action, const char* name,
                  RingBuffer<char>& keypadBuffer);
  void requestFrame(uint32_t sequence, GUI& gui);
  void sendNextTile();

  void writeResponse(uint32_t sequence, const char* status, const char* detail);
  void writeTx(size_t length);
  static bool parseSequence(const char* text, uint32_t& sequence);
  static bool parseIndex(const char* text, uint8_t maximum, uint8_t& value);
  static bool lookupKey(const char* name, char& code, uint32_t& mask);
  static uint32_t crc32(const uint8_t* data, size_t length);
  static size_t encodeBase64(const uint8_t* data, size_t length, char* output, size_t capacity);
};

#endif // WIPHONE_TEST_HARNESS
#endif // _WIPHONE_TEST_HARNESS_H_
