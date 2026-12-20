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

#include <stddef.h>
#include <stdint.h>

static const uint8_t SYSTEM_BENCHMARK_WARMUP_COUNT = 1;
static const uint8_t SYSTEM_BENCHMARK_REPETITION_COUNT = 9;
static const uint8_t SYSTEM_BENCHMARK_DOMAIN_COUNT = 6;
static const uint8_t SYSTEM_BENCHMARK_TEST_COUNT = 17;
static const uint8_t SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT = 6;
static const uint8_t SYSTEM_BENCHMARK_MAX_DOMAIN_TESTS = 6;
static const size_t SYSTEM_BENCHMARK_PROFILE_ID_CAPACITY = 24;
static const size_t SYSTEM_BENCHMARK_BUILD_ID_CAPACITY = 20;

enum SystemBenchmarkRunStatus : uint8_t {
  SYSTEM_BENCHMARK_NOT_RUN = 0,
  SYSTEM_BENCHMARK_RUNNING,
  SYSTEM_BENCHMARK_PASS,
  SYSTEM_BENCHMARK_CALIBRATION,
  SYSTEM_BENCHMARK_INVALID,
  SYSTEM_BENCHMARK_BLOCKED,
  SYSTEM_BENCHMARK_FAIL,
  SYSTEM_BENCHMARK_UNSAFE,
  SYSTEM_BENCHMARK_CANCELLED
};

enum SystemBenchmarkDiagnosticStatus : uint8_t {
  SYSTEM_BENCHMARK_DIAGNOSTIC_NOT_RUN = 0,
  SYSTEM_BENCHMARK_DIAGNOSTIC_PASS,
  SYSTEM_BENCHMARK_DIAGNOSTIC_SKIP,
  SYSTEM_BENCHMARK_DIAGNOSTIC_FAIL,
  SYSTEM_BENCHMARK_DIAGNOSTIC_UNSAFE
};

enum SystemBenchmarkDiagnosticId : uint8_t {
  SYSTEM_BENCHMARK_DIAGNOSTIC_PASSIVE_TELEMETRY = 1,
  SYSTEM_BENCHMARK_DIAGNOSTIC_SPIFFS_SCRATCH,
  SYSTEM_BENCHMARK_DIAGNOSTIC_SD_SCRATCH,
  SYSTEM_BENCHMARK_DIAGNOSTIC_RAW_VSPI_LCD_DMA,
  SYSTEM_BENCHMARK_DIAGNOSTIC_WIFI_FRAMED_ECHO,
  SYSTEM_BENCHMARK_DIAGNOSTIC_AUDIO_SKIP_UNSAFE_RESTORE
};

enum SystemBenchmarkProfileFreezeState : uint8_t {
  SYSTEM_BENCHMARK_PROFILE_PRECALIBRATION = 0,
  SYSTEM_BENCHMARK_PROFILE_FROZEN = 1
};

enum SystemBenchmarkGoldenState : uint8_t {
  SYSTEM_BENCHMARK_GOLDEN_PRECALIBRATION = 0,
  SYSTEM_BENCHMARK_GOLDEN_FROZEN = 1
};

enum SystemBenchmarkOracleClass : uint8_t {
  SYSTEM_BENCHMARK_ORACLE_HOST_SAFE = 0,
  SYSTEM_BENCHMARK_ORACLE_TARGET_ONLY = 1
};

enum SystemBenchmarkDomainId : uint8_t {
  SYSTEM_BENCHMARK_DOMAIN_CPU = 1,
  SYSTEM_BENCHMARK_DOMAIN_MEMORY = 2,
  SYSTEM_BENCHMARK_DOMAIN_CODEC = 3,
  SYSTEM_BENCHMARK_DOMAIN_GRAPHICS = 4,
  SYSTEM_BENCHMARK_DOMAIN_DISPLAY = 5,
  SYSTEM_BENCHMARK_DOMAIN_STORAGE = 6
};

enum SystemBenchmarkTestId : uint16_t {
  SYSTEM_BENCHMARK_TEST_CPU_INT_MIX = 0x0101,
  SYSTEM_BENCHMARK_TEST_CPU_Q16_FIR = 0x0102,
  SYSTEM_BENCHMARK_TEST_CPU_FLOAT_POLY = 0x0103,
  SYSTEM_BENCHMARK_TEST_CPU_DOUBLE_POLY = 0x0104,
  SYSTEM_BENCHMARK_TEST_CPU_DUAL_INT_MIX = 0x0105,
  SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_SEQUENTIAL = 0x0201,
  SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_MEMCPY = 0x0202,
  SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_SEQUENTIAL = 0x0203,
  SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_MEMCPY = 0x0204,
  SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_TO_PSRAM = 0x0205,
  SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_TO_INTERNAL = 0x0206,
  SYSTEM_BENCHMARK_TEST_CODEC_MULAW = 0x0301,
  SYSTEM_BENCHMARK_TEST_CODEC_ALAW = 0x0302,
  SYSTEM_BENCHMARK_TEST_CODEC_G722 = 0x0303,
  SYSTEM_BENCHMARK_TEST_GRAPHICS_SCENES = 0x0401,
  SYSTEM_BENCHMARK_TEST_DISPLAY_PUSH = 0x0501,
  SYSTEM_BENCHMARK_TEST_STORAGE_FLASH_READ = 0x0601
};

struct SystemBenchmarkFailure {
  SystemBenchmarkTestId testId;
  uint32_t expectedCrc;
  uint32_t actualCrc;
};

struct SystemBenchmarkTestResult {
  SystemBenchmarkTestId testId;
  SystemBenchmarkRunStatus status;
  uint32_t workloadUnits;
  uint32_t durationsUs[SYSTEM_BENCHMARK_REPETITION_COUNT];
  uint32_t medianUs;
  uint32_t expectedCrc;
  uint32_t actualCrc;
  uint32_t score;
};

struct SystemBenchmarkDomainResult {
  SystemBenchmarkDomainId domainId;
  SystemBenchmarkRunStatus status;
  uint8_t testCount;
  uint32_t score;
};

struct SystemBenchmarkDiagnosticResult {
  SystemBenchmarkDiagnosticId diagnosticId;
  SystemBenchmarkDiagnosticStatus status;
  uint32_t bytes;
  uint32_t durationUs;
  const char* error;
};

struct SystemBenchmarkExtendedResult {
  SystemBenchmarkDiagnosticStatus status;
  uint8_t diagnosticCount;
  bool safeCleanup;
  SystemBenchmarkDiagnosticResult diagnostics[SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT];
};

struct SystemBenchmarkRunResult {
  SystemBenchmarkRunStatus status;
  bool safeCleanup;
  char profileId[SYSTEM_BENCHMARK_PROFILE_ID_CAPACITY];
  char buildId[SYSTEM_BENCHMARK_BUILD_ID_CAPACITY];
  uint32_t profileCrc;
  uint32_t hardwareCrc;
  uint32_t workCrc;
  SystemBenchmarkFailure firstFailure;
  SystemBenchmarkTestResult tests[SYSTEM_BENCHMARK_TEST_COUNT];
  SystemBenchmarkDomainResult domains[SYSTEM_BENCHMARK_DOMAIN_COUNT];
  uint32_t globalScore;
  SystemBenchmarkExtendedResult extended;
};

static_assert(SYSTEM_BENCHMARK_REPETITION_COUNT == 9,
              "SYSSTD240V1 requires exactly nine measured repetitions");
static_assert(SYSTEM_BENCHMARK_TEST_COUNT == 17,
              "SYSSTD240V1 test capacity must match the fixed profile order");
static_assert(SYSTEM_BENCHMARK_DIAGNOSTIC_COUNT == 6,
              "SYSEXT240V1 diagnostic capacity must match the fixed order");
