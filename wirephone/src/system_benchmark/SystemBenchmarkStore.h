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

class SystemBenchmarkStore {
public:
  static const uint8_t TEST_COUNT = 17;
  static const uint8_t DOMAIN_COUNT = 6;

  enum LoadStatus : uint8_t {
    BASELINE_NONE,
    BASELINE_MATCH,
    BASELINE_INCOMPATIBLE,
    BASELINE_CORRUPT
  };

  struct Record {
    char profileId[16];
    char buildId[24];
    char firmware[16];
    char provenance[12];
    uint32_t profileCrc;
    uint32_t hardwareCrc;
    uint32_t workCrc;
    uint32_t medians[TEST_COUNT];
    uint32_t subtestScores[TEST_COUNT];
    uint32_t domainScores[DOMAIN_COUNT];
    uint32_t globalScore;
    uint32_t recordCrc;
  };

  SystemBenchmarkStore();

  LoadStatus load(uint32_t expectedProfileCrc, uint32_t expectedHardwareCrc);
  bool save(const Record& record);
  bool clear();

  LoadStatus status() const;
  const Record& record() const;
  int32_t globalDeltaBasisPoints(uint32_t currentGlobalScore) const;

  static uint32_t computeRecordCrc(const Record& record);

private:
  static const char* const FILE_NAME;

  Record saved;
  LoadStatus loadStatus;

  static bool parseDecimal(const char* text, uint32_t& value);
  static bool parseHex(const char* text, uint32_t& value);
  static bool parseList(const char* text, uint32_t* values, size_t count);
  static bool copyField(char* destination, size_t capacity, const char* source);
  static bool formatList(const uint32_t* values, size_t count,
                         char* output, size_t capacity);
  static uint32_t crc32Update(uint32_t crc, const uint8_t* bytes,
                              size_t length);
  static uint32_t crc32U32(uint32_t crc, uint32_t value);
  static uint32_t crc32String(uint32_t crc, const char* value);
};
