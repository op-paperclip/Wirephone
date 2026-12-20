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

#include "SystemBenchmarkStore.h"

#include "../../Storage.h"

#include <SPIFFS.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

const char* const SystemBenchmarkStore::FILE_NAME = "/system_benchmark.ini";
const uint8_t SystemBenchmarkStore::TEST_COUNT;
const uint8_t SystemBenchmarkStore::DOMAIN_COUNT;

SystemBenchmarkStore::SystemBenchmarkStore()
  : loadStatus(BASELINE_NONE)
{
  memset(&saved, 0, sizeof(saved));
}

SystemBenchmarkStore::LoadStatus SystemBenchmarkStore::load(
    uint32_t expectedProfileCrc, uint32_t expectedHardwareCrc)
{
  memset(&saved, 0, sizeof(saved));
  IniFile ini(FILE_NAME);
  if (!ini.load()) {
    loadStatus = SPIFFS.exists(FILE_NAME) ? BASELINE_CORRUPT : BASELINE_NONE;
    return loadStatus;
  }
  if (ini.isEmpty() || strcmp(ini[0].getValueSafe("schema", ""), "V1") ||
      !copyField(saved.profileId, sizeof(saved.profileId),
                 ini[0].getValueSafe("profile", "")) ||
      !copyField(saved.buildId, sizeof(saved.buildId),
                 ini[0].getValueSafe("build", "")) ||
      !copyField(saved.firmware, sizeof(saved.firmware),
                 ini[0].getValueSafe("firmware", "")) ||
      !copyField(saved.provenance, sizeof(saved.provenance),
                 ini[0].getValueSafe("provenance", "")) ||
      !parseHex(ini[0].getValueSafe("profileCrc", ""), saved.profileCrc) ||
      !parseHex(ini[0].getValueSafe("hardwareCrc", ""), saved.hardwareCrc) ||
      !parseHex(ini[0].getValueSafe("workCrc", ""), saved.workCrc) ||
      !parseList(ini[0].getValueSafe("medians", ""), saved.medians,
                 TEST_COUNT) ||
      !parseList(ini[0].getValueSafe("subtestScores", ""),
                 saved.subtestScores, TEST_COUNT) ||
      !parseList(ini[0].getValueSafe("domainScores", ""),
                 saved.domainScores, DOMAIN_COUNT) ||
      !parseDecimal(ini[0].getValueSafe("globalScore", ""),
                    saved.globalScore) ||
      !parseHex(ini[0].getValueSafe("recordCrc", ""), saved.recordCrc) ||
      saved.globalScore == 0 || saved.recordCrc != computeRecordCrc(saved)) {
    memset(&saved, 0, sizeof(saved));
    loadStatus = BASELINE_CORRUPT;
    return loadStatus;
  }

  loadStatus = saved.profileCrc == expectedProfileCrc &&
               saved.hardwareCrc == expectedHardwareCrc
      ? BASELINE_MATCH : BASELINE_INCOMPATIBLE;
  return loadStatus;
}

bool SystemBenchmarkStore::save(const Record& record)
{
  if (!record.profileId[0] || !record.buildId[0] || !record.firmware[0] ||
      !record.provenance[0] || record.profileCrc == 0 ||
      record.hardwareCrc == 0 || record.workCrc == 0 ||
      record.globalScore == 0) {
    return false;
  }
  for (uint8_t index = 0; index < TEST_COUNT; ++index) {
    if (record.medians[index] == 0 || record.subtestScores[index] == 0) {
      return false;
    }
  }
  for (uint8_t index = 0; index < DOMAIN_COUNT; ++index) {
    if (record.domainScores[index] == 0) {
      return false;
    }
  }

  Record next = record;
  next.recordCrc = computeRecordCrc(next);

  IniFile ini(FILE_NAME);
  if (SPIFFS.exists(FILE_NAME) && !ini.load()) {
    return false;
  }

  char medians[224];
  char subtestScores[224];
  char domainScores[96];
  if (!formatList(next.medians, TEST_COUNT, medians, sizeof(medians)) ||
      !formatList(next.subtestScores, TEST_COUNT, subtestScores,
                  sizeof(subtestScores)) ||
      !formatList(next.domainScores, DOMAIN_COUNT, domainScores,
                  sizeof(domainScores))) {
    return false;
  }

  char value[24];
  ini[0]["schema"] = "V1";
  ini[0]["profile"] = next.profileId;
  ini[0]["build"] = next.buildId;
  ini[0]["firmware"] = next.firmware;
  ini[0]["provenance"] = next.provenance;
  snprintf(value, sizeof(value), "%08X", static_cast<unsigned>(next.profileCrc));
  ini[0]["profileCrc"] = value;
  snprintf(value, sizeof(value), "%08X", static_cast<unsigned>(next.hardwareCrc));
  ini[0]["hardwareCrc"] = value;
  snprintf(value, sizeof(value), "%08X", static_cast<unsigned>(next.workCrc));
  ini[0]["workCrc"] = value;
  ini[0]["medians"] = medians;
  ini[0]["subtestScores"] = subtestScores;
  ini[0]["domainScores"] = domainScores;
  snprintf(value, sizeof(value), "%u", static_cast<unsigned>(next.globalScore));
  ini[0]["globalScore"] = value;
  snprintf(value, sizeof(value), "%08X", static_cast<unsigned>(next.recordCrc));
  ini[0]["recordCrc"] = value;

  if (!ini.store()) {
    return false;
  }
  saved = next;
  loadStatus = BASELINE_MATCH;
  return true;
}

bool SystemBenchmarkStore::clear()
{
  static const char* const paths[] = {
    FILE_NAME,
    "/system_benchmark.ini.tmp",
    "/system_benchmark.ini.bak"
  };
  bool removed = true;
  for (size_t index = 0; index < sizeof(paths) / sizeof(paths[0]); ++index) {
    if (SPIFFS.exists(paths[index]) && !SPIFFS.remove(paths[index])) {
      removed = false;
    }
  }
  for (size_t index = 0; index < sizeof(paths) / sizeof(paths[0]); ++index) {
    removed = removed && !SPIFFS.exists(paths[index]);
  }
  if (!removed) {
    return false;
  }
  memset(&saved, 0, sizeof(saved));
  loadStatus = BASELINE_NONE;
  return true;
}

SystemBenchmarkStore::LoadStatus SystemBenchmarkStore::status() const
{
  return loadStatus;
}

const SystemBenchmarkStore::Record& SystemBenchmarkStore::record() const
{
  return saved;
}

int32_t SystemBenchmarkStore::globalDeltaBasisPoints(
    uint32_t currentGlobalScore) const
{
  if (loadStatus != BASELINE_MATCH || saved.globalScore == 0) {
    return 0;
  }
  int64_t difference = static_cast<int64_t>(currentGlobalScore) -
                       static_cast<int64_t>(saved.globalScore);
  int64_t numerator = difference * 10000;
  int64_t rounded = numerator >= 0
      ? numerator + saved.globalScore / 2
      : numerator - saved.globalScore / 2;
  int64_t delta = rounded / saved.globalScore;
  if (delta > INT32_MAX) {
    return INT32_MAX;
  }
  if (delta < INT32_MIN) {
    return INT32_MIN;
  }
  return static_cast<int32_t>(delta);
}

uint32_t SystemBenchmarkStore::computeRecordCrc(const Record& record)
{
  uint32_t crc = 0xFFFFFFFFu;
  crc = crc32String(crc, record.profileId);
  crc = crc32String(crc, record.buildId);
  crc = crc32String(crc, record.firmware);
  crc = crc32String(crc, record.provenance);
  crc = crc32U32(crc, record.profileCrc);
  crc = crc32U32(crc, record.hardwareCrc);
  crc = crc32U32(crc, record.workCrc);
  for (uint8_t index = 0; index < TEST_COUNT; ++index) {
    crc = crc32U32(crc, record.medians[index]);
  }
  for (uint8_t index = 0; index < TEST_COUNT; ++index) {
    crc = crc32U32(crc, record.subtestScores[index]);
  }
  for (uint8_t index = 0; index < DOMAIN_COUNT; ++index) {
    crc = crc32U32(crc, record.domainScores[index]);
  }
  crc = crc32U32(crc, record.globalScore);
  return ~crc;
}

bool SystemBenchmarkStore::parseDecimal(const char* text, uint32_t& value)
{
  if (text == NULL || *text == '\0') {
    return false;
  }
  uint32_t parsed = 0;
  for (const char* cursor = text; *cursor != '\0'; ++cursor) {
    if (*cursor < '0' || *cursor > '9') {
      return false;
    }
    uint32_t digit = static_cast<uint32_t>(*cursor - '0');
    if (parsed > (UINT32_MAX - digit) / 10u) {
      return false;
    }
    parsed = parsed * 10u + digit;
  }
  value = parsed;
  return true;
}

bool SystemBenchmarkStore::parseHex(const char* text, uint32_t& value)
{
  if (text == NULL || strlen(text) != 8) {
    return false;
  }
  uint32_t parsed = 0;
  for (uint8_t index = 0; index < 8; ++index) {
    char character = text[index];
    uint8_t digit;
    if (character >= '0' && character <= '9') {
      digit = character - '0';
    } else if (character >= 'A' && character <= 'F') {
      digit = character - 'A' + 10;
    } else if (character >= 'a' && character <= 'f') {
      digit = character - 'a' + 10;
    } else {
      return false;
    }
    parsed = (parsed << 4) | digit;
  }
  value = parsed;
  return true;
}

bool SystemBenchmarkStore::parseList(
    const char* text, uint32_t* values, size_t count)
{
  if (text == NULL || values == NULL) {
    return false;
  }
  const char* cursor = text;
  for (size_t index = 0; index < count; ++index) {
    const char* separator = strchr(cursor, ';');
    size_t length = separator != NULL
        ? static_cast<size_t>(separator - cursor) : strlen(cursor);
    if (length == 0 || length >= 16 ||
        (index + 1 < count) != (separator != NULL)) {
      return false;
    }
    char number[16];
    memcpy(number, cursor, length);
    number[length] = '\0';
    if (!parseDecimal(number, values[index])) {
      return false;
    }
    cursor = separator != NULL ? separator + 1 : cursor + length;
  }
  return *cursor == '\0';
}

bool SystemBenchmarkStore::copyField(
    char* destination, size_t capacity, const char* source)
{
  if (destination == NULL || source == NULL || capacity == 0) {
    return false;
  }
  size_t length = strlen(source);
  if (length == 0 || length >= capacity) {
    return false;
  }
  for (size_t index = 0; index < length; ++index) {
    unsigned char character = static_cast<unsigned char>(source[index]);
    if (character < 0x21 || character > 0x7E ||
        character == ';' || character == ',' || character == '=') {
      return false;
    }
  }
  memcpy(destination, source, length + 1);
  return true;
}

bool SystemBenchmarkStore::formatList(
    const uint32_t* values, size_t count, char* output, size_t capacity)
{
  if (values == NULL || output == NULL || capacity == 0) {
    return false;
  }
  size_t used = 0;
  output[0] = '\0';
  for (size_t index = 0; index < count; ++index) {
    int length = snprintf(output + used, capacity - used, "%s%u",
                          index == 0 ? "" : ";",
                          static_cast<unsigned>(values[index]));
    if (length < 0 || static_cast<size_t>(length) >= capacity - used) {
      output[0] = '\0';
      return false;
    }
    used += static_cast<size_t>(length);
  }
  return true;
}

uint32_t SystemBenchmarkStore::crc32Update(
    uint32_t crc, const uint8_t* bytes, size_t length)
{
  for (size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u &
            static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
    }
  }
  return crc;
}

uint32_t SystemBenchmarkStore::crc32U32(uint32_t crc, uint32_t value)
{
  uint8_t bytes[4] = {
    static_cast<uint8_t>(value),
    static_cast<uint8_t>(value >> 8),
    static_cast<uint8_t>(value >> 16),
    static_cast<uint8_t>(value >> 24)
  };
  return crc32Update(crc, bytes, sizeof(bytes));
}

uint32_t SystemBenchmarkStore::crc32String(uint32_t crc, const char* value)
{
  size_t length = value != NULL ? strlen(value) : 0;
  crc = crc32U32(crc, static_cast<uint32_t>(length));
  return crc32Update(crc, reinterpret_cast<const uint8_t*>(value), length);
}
