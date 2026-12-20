/*
 * Deterministic Gravity Defied display benchmark for the WiPhone UART harness.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#if defined(WIPHONE_TEST_HARNESS) && defined(BUILD_GAMES)

#include <Arduino.h>
#include "GravityBenchmarkDisplay.h"

class GUI;
class GravitySession;
class TFT_eSprite;

struct GravityBenchmarkTiming {
  uint32_t count;
  uint64_t sumUs;
  uint32_t minUs;
  uint32_t maxUs;

  GravityBenchmarkTiming();
  void reset();
  void add(uint32_t durationUs);
  uint32_t reportedMin() const;
};

struct GravityBenchmarkResult {
  bool passed;
  const char* error;
  uint32_t profileCrc;
  uint32_t cpuMHz;
  uint32_t steps;
  uint32_t simulationMs;
  uint32_t gameMs;
  uint32_t frames;
  uint32_t pushes;
  uint64_t wallUs;
  int finishResult;
  uint32_t finishStep;
  uint32_t workCrc;
  uint32_t frameCrc;
  GravityBenchmarkTiming physics;
  GravityBenchmarkTiming render;
  GravityBenchmarkTiming lcd;
  uint32_t lateFrames;
  uint64_t lateSumUs;
  uint32_t lateMaxUs;
};

class GravityBenchmark {
public:
  static const char* const PROFILE;
  static const uint32_t PHYSICS_STEPS = 750;
  static const uint32_t SIMULATION_MS = 15000;
  static const uint32_t FRAME_COUNT = 300;
  static const uint32_t FRAME_PERIOD_US = 45000;
  static const uint32_t MIN_FPS_MILLI = 22000;
  static const uint32_t TIMEOUT_US = 45000000;

  GravityBenchmark();
  ~GravityBenchmark();

  bool start(GUI& gui, const char*& error);
  void service(GUI& gui);
  bool isActive() const;
  bool hasResult() const;
  const GravityBenchmarkResult& getResult() const;
  void clearResult();

private:
  enum Phase {
    IDLE,
    WARMUP,
    RUN,
    DRAIN,
    FINALIZE,
    FAULT
  };

  Phase phase;
  GravitySession* session;
  TFT_eSprite* sprite;
  GravityBenchmarkDisplay display;
  GravityBenchmarkResult result;
  uint32_t wallStartedAt;
  uint32_t nextFrameAt;
  uint32_t drainStartedAt;
  uint32_t submittedPushes;
  uint32_t workCrcState;
  const char* pendingError;
  uint8_t* originalFrameBuffer;
  uint8_t* alternateFrameBuffer;
  uint8_t* transferFrameBuffer;
  const uint8_t* lastSubmittedFrame;
  bool frameReady;
  bool oldPerspective;
  bool oldShadows;
  bool resultReady;
  bool finalizationPending;
  uint32_t spiffsCrcBefore;

  void resetResult();
  void serviceWarmup(GUI& gui);
  void serviceRun(GUI& gui);
  void serviceDrain(GUI& gui);
  void serviceFault(GUI& gui);
  bool pollCompletedPush();
  void beginDrain(const char* error);
  void finalize(GUI& gui);
  void finishFinalization(GUI& gui, bool displayRestored,
                          bool framesRestored);
  void releaseSession();
  bool allocateFrameBuffers(const char*& error);
  bool submitRenderedFrame(const char*& error);
  bool releaseFrameBuffers(const char*& error);
  void drawResultScreen(GUI& gui);
  void updateStepCrc(uint32_t step, int vertical, int horizontal, int rawResult);
  void updateFrameCrcSample(uint32_t frame);
  uint32_t calculateProfileCrc() const;
  static bool calculateSpiffsCrc(uint32_t& result);
  static void inputForStep(uint32_t step, int& vertical, int& horizontal);
  static uint32_t crc32(const uint8_t* data, size_t length);
  static void crcAddByte(uint32_t& crc, uint8_t value);
  static void crcAddU32(uint32_t& crc, uint32_t value);
};

#endif
