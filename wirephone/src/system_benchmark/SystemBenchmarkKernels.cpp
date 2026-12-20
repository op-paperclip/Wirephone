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
#include "SystemBenchmarkKernels.h"

#include "../audio/g711.h"
#include "../audio/g722_decoder.h"
#include "../audio/g722_encoder.h"

#include <limits.h>
#include <string.h>

static uint32_t xorshift32(uint32_t state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

static uint32_t rotateLeft(uint32_t value, uint8_t count) {
  count &= 31u;
  if (count == 0u) {
    return value;
  }
  return (value << count) | (value >> (32u - count));
}

static int32_t signedUpper16(uint32_t value) {
  uint32_t raw = value >> 16;
  return raw >= 0x8000u ? static_cast<int32_t>(raw) - 0x10000L
         : static_cast<int32_t>(raw);
}

static void fillPseudoRandom(uint8_t* data, size_t length, uint32_t seed) {
  for (size_t index = 0; index < length; ++index) {
    seed = xorshift32(seed);
    data[index] = static_cast<uint8_t>(seed >> 24);
  }
}

SystemBenchmarkCrc32::SystemBenchmarkCrc32() {
  reset();
}

void SystemBenchmarkCrc32::reset() {
  state = 0xFFFFFFFFu;
}

void SystemBenchmarkCrc32::addBytes(const void* data, size_t length) {
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  for (size_t index = 0; index < length; ++index) {
    state ^= bytes[index];
    for (uint8_t bit = 0; bit < 8u; ++bit) {
      state = (state >> 1) ^ ((state & 1u) ? 0xEDB88320u : 0u);
    }
  }
}

void SystemBenchmarkCrc32::addU8(uint8_t value) {
  addBytes(&value, sizeof(value));
}

void SystemBenchmarkCrc32::addU16(uint16_t value) {
  uint8_t bytes[2] = {
    static_cast<uint8_t>(value),
    static_cast<uint8_t>(value >> 8)
  };
  addBytes(bytes, sizeof(bytes));
}

void SystemBenchmarkCrc32::addI16(int16_t value) {
  addU16(static_cast<uint16_t>(value));
}

void SystemBenchmarkCrc32::addU32(uint32_t value) {
  uint8_t bytes[4] = {
    static_cast<uint8_t>(value),
    static_cast<uint8_t>(value >> 8),
    static_cast<uint8_t>(value >> 16),
    static_cast<uint8_t>(value >> 24)
  };
  addBytes(bytes, sizeof(bytes));
}

void SystemBenchmarkCrc32::addI32(int32_t value) {
  addU32(static_cast<uint32_t>(value));
}

void SystemBenchmarkCrc32::addU64(uint64_t value) {
  uint8_t bytes[8];
  for (uint8_t index = 0; index < 8u; ++index) {
    bytes[index] = static_cast<uint8_t>(value >> (index * 8u));
  }
  addBytes(bytes, sizeof(bytes));
}

void SystemBenchmarkCrc32::addI64(int64_t value) {
  addU64(static_cast<uint64_t>(value));
}

void SystemBenchmarkCrc32::addFloat(float value) {
  uint32_t bits;
  static_assert(sizeof(bits) == sizeof(value), "float must be IEEE-754 binary32");
  memcpy(&bits, &value, sizeof(bits));
  addU32(bits);
}

void SystemBenchmarkCrc32::addDouble(double value) {
  uint64_t bits;
  static_assert(sizeof(bits) == sizeof(value), "double must be IEEE-754 binary64");
  memcpy(&bits, &value, sizeof(bits));
  addU64(bits);
}

uint32_t SystemBenchmarkCrc32::finish() const {
  return state ^ 0xFFFFFFFFu;
}

uint32_t systemBenchmarkCrc32(const void* data, size_t length) {
  SystemBenchmarkCrc32 crc;
  crc.addBytes(data, length);
  return crc.finish();
}

uint32_t systemBenchmarkWorkCrc(const SystemBenchmarkTestResult* results,
                                size_t count) {
  if (results == NULL || count == 0u ||
      count > SYSTEM_BENCHMARK_TEST_COUNT) {
    return 0u;
  }
  SystemBenchmarkCrc32 crc;
  for (size_t index = 0; index < count; ++index) {
    crc.addU16(static_cast<uint16_t>(results[index].testId));
    crc.addU32(results[index].workloadUnits);
    crc.addU32(results[index].actualCrc);
  }
  return crc.finish();
}

SystemBenchmarkIntMixResult systemBenchmarkRunIntMix(uint32_t seed,
                                                     uint32_t iterations) {
  SystemBenchmarkIntMixResult result = { seed, seed ^ 0xA5A5A5A5u };
  for (uint32_t index = 0; index < iterations; ++index) {
    result.state = xorshift32(result.state);
    uint32_t mixed = result.state * SYSTEM_BENCHMARK_INT_MULTIPLIER +
                     SYSTEM_BENCHMARK_INT_INCREMENT;
    uint8_t rotation = static_cast<uint8_t>((result.state >> 27) + 1u);
    result.accumulator = rotateLeft(result.accumulator ^ mixed, rotation) +
                         result.state + index;
  }
  return result;
}

static int32_t roundAndSaturateQ16(int64_t accumulator,
                                  uint32_t& saturationCount) {
  int64_t rounded;
  if (accumulator >= 0) {
    rounded = (accumulator + 0x8000LL) >> 16;
  } else {
    rounded = -(((-accumulator) + 0x8000LL) >> 16);
  }
  if (rounded > INT32_MAX) {
    ++saturationCount;
    return INT32_MAX;
  }
  if (rounded < INT32_MIN) {
    ++saturationCount;
    return INT32_MIN;
  }
  return static_cast<int32_t>(rounded);
}

SystemBenchmarkQ16FirResult systemBenchmarkRunQ16Fir() {
  SystemBenchmarkQ16FirResult result;
  result.finalSeed = SYSTEM_BENCHMARK_Q16_SEED;
  result.rolling = 0x31415926u;
  result.sum = 0;
  result.saturationCount = 0u;
  memset(result.history, 0, sizeof(result.history));
  uint8_t position = 0u;

  for (uint32_t sampleIndex = 0;
       sampleIndex < SYSTEM_BENCHMARK_Q16_OUTPUT_SAMPLES;
       ++sampleIndex) {
    result.finalSeed = xorshift32(result.finalSeed);
    result.history[position] = signedUpper16(result.finalSeed);
    int64_t accumulator = 0;
    for (uint8_t tap = 0; tap < 16u; ++tap) {
      uint8_t historyIndex = static_cast<uint8_t>((position - tap) & 15u);
      accumulator += static_cast<int64_t>(result.history[historyIndex]) *
                     SYSTEM_BENCHMARK_Q16_COEFFICIENTS[tap];
    }
    int32_t output = roundAndSaturateQ16(accumulator,
                                         result.saturationCount);
    result.sum += output;
    result.rolling = rotateLeft(result.rolling, 5u) ^
                     static_cast<uint32_t>(output) ^ sampleIndex;
    position = static_cast<uint8_t>((position + 1u) & 15u);
  }
  return result;
}

static float floatFromBits(uint32_t bits) {
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static double doubleFromBits(uint64_t bits) {
  double value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

SystemBenchmarkFloatPolyResult systemBenchmarkRunFloatPoly() {
  SystemBenchmarkFloatPolyResult result = {
    SYSTEM_BENCHMARK_FLOAT_SEED, 0.0f, 0.0f
  };
  float coefficients[8];
  for (uint8_t index = 0; index < 8u; ++index) {
    coefficients[index] = floatFromBits(
                            SYSTEM_BENCHMARK_FLOAT_COEFFICIENT_BITS[index]);
  }
  for (uint32_t index = 0; index < SYSTEM_BENCHMARK_FLOAT_INPUTS; ++index) {
    result.finalSeed = xorshift32(result.finalSeed);
    float input = static_cast<float>(signedUpper16(result.finalSeed)) /
                  32768.0f;
    float output = coefficients[0];
    for (uint8_t coefficient = 1u; coefficient < 8u; ++coefficient) {
      output = output * input + coefficients[coefficient];
    }
    result.sum = result.sum + output;
    result.rolling = result.rolling * 0.5f + output * 0.25f;
  }
  return result;
}

SystemBenchmarkDoublePolyResult systemBenchmarkRunDoublePoly() {
  SystemBenchmarkDoublePolyResult result = {
    SYSTEM_BENCHMARK_DOUBLE_SEED, 0.0, 0.0
  };
  double coefficients[8];
  for (uint8_t index = 0; index < 8u; ++index) {
    coefficients[index] = doubleFromBits(
                            SYSTEM_BENCHMARK_DOUBLE_COEFFICIENT_BITS[index]);
  }
  for (uint32_t index = 0; index < SYSTEM_BENCHMARK_DOUBLE_INPUTS; ++index) {
    result.finalSeed = xorshift32(result.finalSeed);
    double input = static_cast<double>(signedUpper16(result.finalSeed)) /
                   32768.0;
    double output = coefficients[0];
    for (uint8_t coefficient = 1u; coefficient < 8u; ++coefficient) {
      output = output * input + coefficients[coefficient];
    }
    result.sum = result.sum + output;
    result.rolling = result.rolling * 0.5 + output * 0.25;
  }
  return result;
}

void systemBenchmarkRunDualIntWorker(SystemBenchmarkDualIntWork* work) {
  if (work == NULL) {
    return;
  }
  work->complete = false;
  work->result = systemBenchmarkRunIntMix(work->seed, work->iterations);
  work->complete = true;
}

SystemBenchmarkDualIntResult systemBenchmarkCombineDualInt(
  const SystemBenchmarkDualIntWork& core0,
  const SystemBenchmarkDualIntWork& core1) {
  SystemBenchmarkDualIntResult result = { core0.result, core1.result };
  return result;
}

uint32_t systemBenchmarkCrcIntMixResult(
  const SystemBenchmarkIntMixResult& result) {
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.state);
  crc.addU32(result.accumulator);
  return crc.finish();
}

uint32_t systemBenchmarkCrcQ16FirResult(
  const SystemBenchmarkQ16FirResult& result) {
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.finalSeed);
  crc.addU32(result.rolling);
  crc.addI64(result.sum);
  crc.addU32(result.saturationCount);
  for (uint8_t index = 0; index < 16u; ++index) {
    crc.addI32(result.history[index]);
  }
  return crc.finish();
}

uint32_t systemBenchmarkCrcFloatPolyResult(
  const SystemBenchmarkFloatPolyResult& result) {
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.finalSeed);
  crc.addFloat(result.sum);
  crc.addFloat(result.rolling);
  return crc.finish();
}

uint32_t systemBenchmarkCrcDoublePolyResult(
  const SystemBenchmarkDoublePolyResult& result) {
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.finalSeed);
  crc.addDouble(result.sum);
  crc.addDouble(result.rolling);
  return crc.finish();
}

uint32_t systemBenchmarkCrcDualIntResult(
  const SystemBenchmarkDualIntResult& result) {
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.core0.state);
  crc.addU32(result.core0.accumulator);
  crc.addU32(result.core1.state);
  crc.addU32(result.core1.accumulator);
  return crc.finish();
}

bool systemBenchmarkValidateMemoryBuffers(
  const SystemBenchmarkMemoryBuffers& buffers) {
  return buffers.internalA != NULL && buffers.internalB != NULL &&
         buffers.psramA != NULL && buffers.psramB != NULL &&
         buffers.internalBytes == SYSTEM_BENCHMARK_INTERNAL_BUFFER_BYTES &&
         buffers.psramBytes == SYSTEM_BENCHMARK_PSRAM_BUFFER_BYTES;
}

bool systemBenchmarkPrepareMemoryTest(SystemBenchmarkTestId testId,
                                      SystemBenchmarkMemoryBuffers& buffers) {
  if (!systemBenchmarkValidateMemoryBuffers(buffers)) {
    return false;
  }
  uint32_t seed = SYSTEM_BENCHMARK_MEMORY_SEED ^
                  static_cast<uint16_t>(testId);
  switch (testId) {
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_SEQUENTIAL:
      memset(buffers.internalA, 0, buffers.internalBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_MEMCPY:
      fillPseudoRandom(buffers.internalA, buffers.internalBytes, seed);
      memset(buffers.internalB, 0, buffers.internalBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_SEQUENTIAL:
      memset(buffers.psramA, 0, buffers.psramBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_MEMCPY:
      fillPseudoRandom(buffers.psramA, buffers.psramBytes, seed);
      memset(buffers.psramB, 0, buffers.psramBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_TO_PSRAM:
      fillPseudoRandom(buffers.internalA, buffers.internalBytes, seed);
      memset(buffers.psramB, 0, buffers.psramBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_TO_INTERNAL:
      fillPseudoRandom(buffers.psramA, buffers.psramBytes, seed);
      memset(buffers.internalB, 0, buffers.internalBytes);
      return true;
    default:
      return false;
  }
}

static uint32_t runSequentialMemory(uint8_t* data, size_t bytes,
                                    uint32_t trafficBytes,
                                    uint32_t seed) {
  uint32_t passes = trafficBytes / static_cast<uint32_t>(bytes * 2u);
  uint32_t sink = seed ^ 0xC3C3C3C3u;
  for (uint32_t pass = 0; pass < passes; ++pass) {
    uint8_t phase = static_cast<uint8_t>(seed + pass * 17u);
    for (size_t index = 0; index < bytes; ++index) {
      data[index] = static_cast<uint8_t>(phase + index * 29u);
    }
    uint32_t passSum = 0u;
    uint8_t sample = 0u;
    size_t sampleIndex = (pass * 131u) % bytes;
    for (size_t index = 0; index < bytes; ++index) {
      uint8_t value = data[index];
      passSum += value;
      if (index == sampleIndex) {
        sample = value;
      }
    }
    sink = rotateLeft(sink + passSum, 3u) ^ sample;
  }
  return sink;
}

static uint32_t runCopyMemory(const uint8_t* source, uint8_t* destination,
                              size_t bytes, uint32_t trafficBytes) {
  uint32_t copies = trafficBytes / static_cast<uint32_t>(bytes);
  uint32_t sink = 0x5A5AA5A5u;
  for (uint32_t copy = 0; copy < copies; ++copy) {
    memcpy(destination, source, bytes);
    sink = rotateLeft(sink, 1u) ^ destination[(copy * 131u) % bytes];
  }
  return sink;
}

static uint32_t runChunkedMemory(const uint8_t* source,
                                 size_t sourceBytes,
                                 uint8_t* destination,
                                 size_t destinationBytes,
                                 uint32_t trafficBytes) {
  uint32_t copies = trafficBytes /
                    SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES;
  uint32_t sink = 0xA55A3CC3u;
  for (uint32_t copy = 0; copy < copies; ++copy) {
    size_t sourceOffset = (copy * SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES) %
                          sourceBytes;
    size_t destinationOffset =
      (copy * SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES) % destinationBytes;
    memcpy(destination + destinationOffset,
           source + sourceOffset,
           SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES);
    sink = rotateLeft(sink, 1u) ^
           destination[destinationOffset +
                       (copy % SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES)];
  }
  return sink;
}

bool systemBenchmarkRunMemoryTest(SystemBenchmarkTestId testId,
                                  SystemBenchmarkMemoryBuffers& buffers,
                                  uint32_t trafficBytes,
                                  uint32_t& sink) {
  if (!systemBenchmarkValidateMemoryBuffers(buffers) || trafficBytes == 0u) {
    return false;
  }
  switch (testId) {
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_SEQUENTIAL:
      sink = runSequentialMemory(buffers.internalA, buffers.internalBytes,
                                 trafficBytes,
                                 SYSTEM_BENCHMARK_MEMORY_SEED ^ 0x0201u);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_MEMCPY:
      sink = runCopyMemory(buffers.internalA, buffers.internalB,
                           buffers.internalBytes, trafficBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_SEQUENTIAL:
      sink = runSequentialMemory(buffers.psramA, buffers.psramBytes,
                                 trafficBytes,
                                 SYSTEM_BENCHMARK_MEMORY_SEED ^ 0x0203u);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_MEMCPY:
      sink = runCopyMemory(buffers.psramA, buffers.psramB,
                           buffers.psramBytes, trafficBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_TO_PSRAM:
      sink = runChunkedMemory(buffers.internalA, buffers.internalBytes,
                              buffers.psramB, buffers.psramBytes,
                              trafficBytes);
      return true;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_TO_INTERNAL:
      sink = runChunkedMemory(buffers.psramA, buffers.psramBytes,
                              buffers.internalB, buffers.internalBytes,
                              trafficBytes);
      return true;
    default:
      return false;
  }
}

uint32_t systemBenchmarkCrcMemoryResult(
  SystemBenchmarkTestId testId,
  const SystemBenchmarkMemoryBuffers& buffers,
  uint32_t sink) {
  if (!systemBenchmarkValidateMemoryBuffers(buffers)) {
    return 0u;
  }
  const uint8_t* data = NULL;
  size_t bytes = 0u;
  switch (testId) {
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_SEQUENTIAL:
      data = buffers.internalA;
      bytes = buffers.internalBytes;
      break;
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_MEMCPY:
      data = buffers.internalB;
      bytes = buffers.internalBytes;
      break;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_SEQUENTIAL:
      data = buffers.psramA;
      bytes = buffers.psramBytes;
      break;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_MEMCPY:
    case SYSTEM_BENCHMARK_TEST_MEMORY_INTERNAL_TO_PSRAM:
      data = buffers.psramB;
      bytes = buffers.psramBytes;
      break;
    case SYSTEM_BENCHMARK_TEST_MEMORY_PSRAM_TO_INTERNAL:
      data = buffers.internalB;
      bytes = buffers.internalBytes;
      break;
    default:
      return 0u;
  }
  SystemBenchmarkCrc32 crc;
  crc.addBytes(data, bytes);
  crc.addU32(sink);
  return crc.finish();
}

void systemBenchmarkGeneratePcm(int16_t* pcm, size_t samples) {
  if (pcm == NULL) {
    return;
  }
  uint32_t state = SYSTEM_BENCHMARK_PCM_SEED;
  for (size_t index = 0; index < samples; ++index) {
    state = xorshift32(state);
    pcm[index] = static_cast<int16_t>(signedUpper16(state));
  }
}

void systemBenchmarkResetG722States(G722_ENC_CTX& encoder,
                                    G722_DEC_CTX& decoder) {
  memset(&encoder, 0, sizeof(encoder));
  memset(&decoder, 0, sizeof(decoder));
  encoder.bits_per_sample = 8;
  encoder.band[0].det = 32;
  encoder.band[1].det = 8;
  decoder.bits_per_sample = 8;
  decoder.band[0].det = 32;
  decoder.band[1].det = 8;
}

bool systemBenchmarkRunG711(SystemBenchmarkTestId testId,
                            const int16_t* pcm,
                            size_t samples,
                            uint8_t* encoded,
                            size_t encodedCapacity,
                            int16_t* decoded,
                            size_t decodedCapacity,
                            SystemBenchmarkCodecResult& result) {
  if (pcm == NULL || encoded == NULL || decoded == NULL ||
      samples != SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES ||
      encodedCapacity < samples || decodedCapacity < samples) {
    return false;
  }
  if (testId == SYSTEM_BENCHMARK_TEST_CODEC_MULAW) {
    ulaw_compress(static_cast<long>(samples), pcm, encoded);
    ulaw_expand(static_cast<long>(samples), encoded, decoded);
  } else if (testId == SYSTEM_BENCHMARK_TEST_CODEC_ALAW) {
    alaw_compress(static_cast<long>(samples), pcm, encoded);
    alaw_expand(static_cast<long>(samples), encoded, decoded);
  } else {
    return false;
  }
  result.encodedBytes = static_cast<uint32_t>(samples);
  result.decodedSamples = static_cast<uint32_t>(samples);
  return true;
}

bool systemBenchmarkRunG722(G722_ENC_CTX& encoder,
                            G722_DEC_CTX& decoder,
                            const int16_t* pcm,
                            size_t samples,
                            uint8_t* encoded,
                            size_t encodedCapacity,
                            int16_t* decoded,
                            size_t decodedCapacity,
                            SystemBenchmarkCodecResult& result) {
  if (pcm == NULL || encoded == NULL || decoded == NULL || samples == 0u ||
      samples > SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES || (samples & 1u) != 0u ||
      encodedCapacity < samples / 2u || decodedCapacity < samples) {
    return false;
  }
  int encodedBytes = g722_encode(&encoder, pcm, static_cast<int>(samples),
                                 encoded);
  if (encodedBytes <= 0 || static_cast<size_t>(encodedBytes) > encodedCapacity) {
    return false;
  }
  int decodedSamples = g722_decode(&decoder, encoded, encodedBytes, decoded);
  if (decodedSamples <= 0 || static_cast<size_t>(decodedSamples) >
      decodedCapacity) {
    return false;
  }
  result.encodedBytes = static_cast<uint32_t>(encodedBytes);
  result.decodedSamples = static_cast<uint32_t>(decodedSamples);
  return decodedSamples == static_cast<int>(samples);
}

uint32_t systemBenchmarkCrcCodecResult(
  const uint8_t* encoded,
  const int16_t* decoded,
  const SystemBenchmarkCodecResult& result) {
  if (encoded == NULL || decoded == NULL) {
    return 0u;
  }
  SystemBenchmarkCrc32 crc;
  crc.addU32(result.encodedBytes);
  crc.addU32(result.decodedSamples);
  crc.addBytes(encoded, result.encodedBytes);
  for (uint32_t index = 0; index < result.decodedSamples; ++index) {
    crc.addI16(decoded[index]);
  }
  return crc.finish();
}

bool systemBenchmarkGetGraphicsSceneContract(
  uint8_t sceneIndex,
  SystemBenchmarkGraphicsSceneContract& contract) {
  if (sceneIndex >= SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT) {
    return false;
  }
  uint32_t state = SYSTEM_BENCHMARK_GRAPHICS_SCENE_SEEDS[sceneIndex];
  contract.index = sceneIndex;
  contract.primitiveVariant = sceneIndex & 3u;
  contract.seed = state;
  state = xorshift32(state);
  contract.background = static_cast<uint16_t>(state);
  state = xorshift32(state);
  contract.foreground = static_cast<uint16_t>(state);
  state = xorshift32(state);
  contract.accent = static_cast<uint16_t>(state);
  return true;
}

uint32_t systemBenchmarkCrcRgb565Frame(const uint16_t* pixels,
                                      size_t pixelCount) {
  if (pixels == NULL || pixelCount !=
      static_cast<size_t>(SYSTEM_BENCHMARK_FRAME_WIDTH) *
      SYSTEM_BENCHMARK_FRAME_HEIGHT) {
    return 0u;
  }
  SystemBenchmarkCrc32 crc;
  for (size_t index = 0; index < pixelCount; ++index) {
    crc.addU16(pixels[index]);
  }
  return crc.finish();
}

bool systemBenchmarkDisplayTransferCompleted(uint32_t completedBytes) {
  return completedBytes == SYSTEM_BENCHMARK_FRAME_BYTES;
}

bool systemBenchmarkMakeStorageReadPlan(uint32_t blobPhysicalAddress,
                                        uint32_t appPartitionAddress,
                                        uint32_t appPartitionBytes,
                                        SystemBenchmarkStorageReadPlan& plan) {
  uint64_t appEnd = static_cast<uint64_t>(appPartitionAddress) +
                    appPartitionBytes;
  uint64_t blobEnd = static_cast<uint64_t>(blobPhysicalAddress) +
                     SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES;
  if (appPartitionBytes == 0u || blobPhysicalAddress < appPartitionAddress ||
      blobEnd > appEnd || appEnd > 0x100000000ULL) {
    return false;
  }
  plan.flashAddress = blobPhysicalAddress;
  plan.blobBytes = SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES;
  plan.repetitions = SYSTEM_BENCHMARK_STORAGE_READ_REPETITIONS;
  plan.chunkBytes = SYSTEM_BENCHMARK_STORAGE_CHUNK_BYTES;
  plan.logicalBytes = SYSTEM_BENCHMARK_STORAGE_LOGICAL_BYTES;
  return true;
}

bool systemBenchmarkIndividualScore(uint32_t referenceTimeUs,
                                    uint32_t measuredMedianUs,
                                    uint32_t& score) {
  if (referenceTimeUs == 0u || measuredMedianUs == 0u) {
    return false;
  }
  uint64_t numerator = static_cast<uint64_t>(referenceTimeUs) *
                       SYSTEM_BENCHMARK_SCORE_SCALE;
  uint64_t rounded = (numerator + measuredMedianUs / 2u) /
                     measuredMedianUs;
  if (rounded == 0u || rounded > SYSTEM_BENCHMARK_MAX_SCORE) {
    return false;
  }
  score = static_cast<uint32_t>(rounded);
  return true;
}

static uint32_t log2Q24(uint32_t value) {
  uint8_t integerPart = 0u;
  uint32_t probe = value;
  while (probe > 1u) {
    probe >>= 1;
    ++integerPart;
  }
  uint64_t normalized = static_cast<uint64_t>(value) <<
                        (31u - integerPart);
  uint32_t fraction = 0u;
  for (uint8_t bit = 0u; bit < SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS;
       ++bit) {
    normalized = (normalized * normalized) >> 31;
    if (normalized >= 0x100000000ULL) {
      normalized >>= 1;
      fraction |= 1u << (SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS - 1u - bit);
    }
  }
  return (static_cast<uint32_t>(integerPart) <<
          SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS) | fraction;
}

static bool exp2Q24(uint32_t value, uint32_t& result) {
  uint32_t integerPart = value >> SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS;
  uint32_t fractionMask = (1u << SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS) - 1u;
  uint32_t fraction = value & fractionMask;
  uint64_t q31 = 0x80000000ULL;
  for (uint8_t bit = 0u; bit < SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS;
       ++bit) {
    uint32_t mask = 1u <<
                    (SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS - 1u - bit);
    if ((fraction & mask) != 0u) {
      q31 = (q31 * SYSTEM_BENCHMARK_EXP2_FRACTION_Q31[bit] +
             0x40000000ULL) >> 31;
    }
  }
  if (integerPart > 31u) {
    return false;
  }
  uint64_t rounded = ((q31 << integerPart) + 0x40000000ULL) >> 31;
  if (rounded == 0u || rounded > SYSTEM_BENCHMARK_MAX_SCORE) {
    return false;
  }
  result = static_cast<uint32_t>(rounded);
  return true;
}

bool systemBenchmarkGeometricMean(const uint32_t* values,
                                  size_t count,
                                  uint32_t& result) {
  if (values == NULL || count == 0u ||
      count > SYSTEM_BENCHMARK_MAX_DOMAIN_TESTS) {
    return false;
  }
  uint64_t sum = 0u;
  for (size_t index = 0; index < count; ++index) {
    if (values[index] == 0u || values[index] > SYSTEM_BENCHMARK_MAX_SCORE) {
      return false;
    }
    sum += log2Q24(values[index]);
  }
  uint32_t average = static_cast<uint32_t>((sum + count / 2u) / count);
  return exp2Q24(average, result);
}
