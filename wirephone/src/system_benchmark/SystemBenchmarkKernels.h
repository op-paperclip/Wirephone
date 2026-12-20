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

#include "SystemBenchmarkProfile.h"

#include "../audio/g722_private.h"

class SystemBenchmarkCrc32 {
public:
  SystemBenchmarkCrc32();

  void reset();
  void addBytes(const void* data, size_t length);
  void addU8(uint8_t value);
  void addU16(uint16_t value);
  void addI16(int16_t value);
  void addU32(uint32_t value);
  void addI32(int32_t value);
  void addU64(uint64_t value);
  void addI64(int64_t value);
  void addFloat(float value);
  void addDouble(double value);
  uint32_t finish() const;

private:
  uint32_t state;
};

struct SystemBenchmarkIntMixResult {
  uint32_t state;
  uint32_t accumulator;
};

struct SystemBenchmarkQ16FirResult {
  uint32_t finalSeed;
  uint32_t rolling;
  int64_t sum;
  uint32_t saturationCount;
  int32_t history[16];
};

struct SystemBenchmarkFloatPolyResult {
  uint32_t finalSeed;
  float sum;
  float rolling;
};

struct SystemBenchmarkDoublePolyResult {
  uint32_t finalSeed;
  double sum;
  double rolling;
};

struct SystemBenchmarkDualIntWork {
  uint32_t seed;
  uint32_t iterations;
  SystemBenchmarkIntMixResult result;
  volatile bool complete;
};

struct SystemBenchmarkDualIntResult {
  SystemBenchmarkIntMixResult core0;
  SystemBenchmarkIntMixResult core1;
};

struct SystemBenchmarkMemoryBuffers {
  uint8_t* internalA;
  uint8_t* internalB;
  uint8_t* psramA;
  uint8_t* psramB;
  size_t internalBytes;
  size_t psramBytes;
};

struct SystemBenchmarkCodecResult {
  uint32_t encodedBytes;
  uint32_t decodedSamples;
};

struct SystemBenchmarkGraphicsSceneContract {
  uint8_t index;
  uint8_t primitiveVariant;
  uint32_t seed;
  uint16_t background;
  uint16_t foreground;
  uint16_t accent;
};

struct SystemBenchmarkStorageReadPlan {
  uint32_t flashAddress;
  uint32_t blobBytes;
  uint32_t repetitions;
  uint32_t chunkBytes;
  uint32_t logicalBytes;
};

// Canonical IEEE CRC32 helpers. The state starts at FFFFFFFF, uses the
// reflected EDB88320 polynomial and is complemented only by finish().
uint32_t systemBenchmarkCrc32(const void* data, size_t length);
uint32_t systemBenchmarkWorkCrc(const SystemBenchmarkTestResult* results,
                                size_t count);

// Timed CPU kernels. Their returned POD results must be consumed and CRC'd
// after the timer has stopped.
SystemBenchmarkIntMixResult systemBenchmarkRunIntMix(uint32_t seed,
                                                     uint32_t iterations);
SystemBenchmarkQ16FirResult systemBenchmarkRunQ16Fir();
SystemBenchmarkFloatPolyResult systemBenchmarkRunFloatPoly();
SystemBenchmarkDoublePolyResult systemBenchmarkRunDoublePoly();
void systemBenchmarkRunDualIntWorker(SystemBenchmarkDualIntWork* work);
SystemBenchmarkDualIntResult systemBenchmarkCombineDualInt(
  const SystemBenchmarkDualIntWork& core0,
  const SystemBenchmarkDualIntWork& core1);

uint32_t systemBenchmarkCrcIntMixResult(
  const SystemBenchmarkIntMixResult& result);
uint32_t systemBenchmarkCrcQ16FirResult(
  const SystemBenchmarkQ16FirResult& result);
uint32_t systemBenchmarkCrcFloatPolyResult(
  const SystemBenchmarkFloatPolyResult& result);
uint32_t systemBenchmarkCrcDoublePolyResult(
  const SystemBenchmarkDoublePolyResult& result);
uint32_t systemBenchmarkCrcDualIntResult(
  const SystemBenchmarkDualIntResult& result);

// Untimed preparation/validation and timed bounded memory kernel. Engine must
// prepare before every warmup or repetition; allocations are caller-owned.
bool systemBenchmarkValidateMemoryBuffers(
  const SystemBenchmarkMemoryBuffers& buffers);
bool systemBenchmarkPrepareMemoryTest(SystemBenchmarkTestId testId,
                                      SystemBenchmarkMemoryBuffers& buffers);
bool systemBenchmarkRunMemoryTest(SystemBenchmarkTestId testId,
                                  SystemBenchmarkMemoryBuffers& buffers,
                                  uint32_t trafficBytes,
                                  uint32_t& sink);
uint32_t systemBenchmarkCrcMemoryResult(
  SystemBenchmarkTestId testId,
  const SystemBenchmarkMemoryBuffers& buffers,
  uint32_t sink);

// Software-only codec contracts. PCM generation/state reset are untimed. The
// encode/decode calls perform no allocation and are the timed kernel surface.
void systemBenchmarkGeneratePcm(int16_t* pcm, size_t samples);
void systemBenchmarkResetG722States(G722_ENC_CTX& encoder,
                                    G722_DEC_CTX& decoder);
bool systemBenchmarkRunG711(SystemBenchmarkTestId testId,
                            const int16_t* pcm,
                            size_t samples,
                            uint8_t* encoded,
                            size_t encodedCapacity,
                            int16_t* decoded,
                            size_t decodedCapacity,
                            SystemBenchmarkCodecResult& result);
bool systemBenchmarkRunG722(G722_ENC_CTX& encoder,
                            G722_DEC_CTX& decoder,
                            const int16_t* pcm,
                            size_t samples,
                            uint8_t* encoded,
                            size_t encodedCapacity,
                            int16_t* decoded,
                            size_t decodedCapacity,
                            SystemBenchmarkCodecResult& result);
uint32_t systemBenchmarkCrcCodecResult(
  const uint8_t* encoded,
  const int16_t* decoded,
  const SystemBenchmarkCodecResult& result);

// Engine-facing contracts only: rendering, synchronous LCD ownership and raw
// flash APIs remain outside kernels.
bool systemBenchmarkGetGraphicsSceneContract(
  uint8_t sceneIndex,
  SystemBenchmarkGraphicsSceneContract& contract);
uint32_t systemBenchmarkCrcRgb565Frame(const uint16_t* pixels,
                                      size_t pixelCount);
bool systemBenchmarkDisplayTransferCompleted(uint32_t completedBytes);
bool systemBenchmarkMakeStorageReadPlan(uint32_t blobPhysicalAddress,
                                        uint32_t appPartitionAddress,
                                        uint32_t appPartitionBytes,
                                        SystemBenchmarkStorageReadPlan& plan);

// Canonical score helpers used by Engine and the host oracle.
bool systemBenchmarkIndividualScore(uint32_t referenceTimeUs,
                                    uint32_t measuredMedianUs,
                                    uint32_t& score);
bool systemBenchmarkGeometricMean(const uint32_t* values,
                                  size_t count,
                                  uint32_t& result);
