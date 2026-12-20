/*
 * Cooperative Gravity Defied game session for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#pragma once

#include <Arduino.h>
#include "../../TFT_eSPI/TFT_eSPI.h"

#include "GravityRenderer.h"

class GravityLevelLoader;
class GravityPhysics;

class GravitySession {
public:
  enum State {
    PLAYING,
    CRASHED,
    FINISHING,
    FINISHED,
    ERROR
  };

  enum Keyset {
    KEYSET_1,
    KEYSET_2,
    KEYSET_3
  };

  struct Settings {
    bool perspective;
    bool shadows;
    bool lookAhead;
    bool driverSprite;
    bool bikeSprite;
    Keyset keyset;

    Settings()
      : perspective(true), shadows(true), lookAhead(true),
        driverSprite(true), bikeSprite(true), keyset(KEYSET_1) {}
  };

  GravitySession(TFT_eSPI& target, int width, int height);
#ifdef WIPHONE_TEST_HARNESS
  GravitySession(TFT_eSPI& target, int width, int height,
                 const uint8_t* levelData, size_t levelSize,
                 uint32_t logicalNow);
#endif
  ~GravitySession();

  bool isReady() const;
  bool startLevel(int set, int track, int league, uint32_t now);
  int levelCount(int set) const;
  const char* levelName(int set, int track) const;
  uint32_t getElapsedMs() const;
  void pressKey(uint32_t keyMask, uint32_t now);
  void prepareRide(uint32_t now, uint32_t heldKeys);
  bool update(uint32_t now, uint32_t heldKeys);
  void restart(uint32_t now);
  void pause(uint32_t now);
  void resume(uint32_t now);
  bool isPaused() const;
  void setSettings(const Settings& value);
  const Settings& getSettings() const;
  void render(uint32_t now);
  State getState() const;
#ifdef WIPHONE_TEST_HARNESS
  bool stepForBenchmark(int vertical, int horizontal, uint32_t logicalNow,
                        int& result);
  uint32_t getSimulationMsForBenchmark() const;
  void getSnapshotForBenchmark(int& progress, int& cameraX,
                               int& cameraY) const;
  static uint32_t physicsPeriodForBenchmark();
  static uint32_t renderPeriodForBenchmark();
#endif

private:
  static const uint32_t PHYSICS_PERIOD_MS = 20;
  static const uint32_t RENDER_PERIOD_MS = 45;
  static const int MAX_CATCH_UP_STEPS = 5;

  TFT_eSPI& target;
  int width;
  int height;
  GravityRenderer renderer;
  GravityLevelLoader* levelLoader;
  GravityPhysics* physics;
  State state;
  uint32_t lastPhysicsAt;
  uint32_t lastRenderAt;
  uint32_t stateDeadline;
  uint32_t elapsedMs;
  uint32_t simulationMs;
  uint32_t pressedKeys;
  uint32_t suppressedKeys;
  int currentSet;
  int currentTrack;
  bool timing;
  bool coastPhysics;
  bool wheelieFinish;
  bool renderRequested;
  bool paused;
  uint32_t deadlineRemaining;
  Settings settings;
  bool appliedPerspective;

  void initialize(const uint8_t* levelData, size_t levelSize,
                  uint32_t logicalNow);
  int advancePhysicsStep(int vertical, int horizontal, uint32_t now);
  void decodeHeldKeys(uint32_t heldKeys, int& vertical,
                      int& horizontal) const;
  void drawOverlay();
};
