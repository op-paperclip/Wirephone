/*
 * Cooperative Gravity Defied game session for WiPhone.
 * Derived from gravity_defied_cpp, licensed under GPL-2.0.
 */
#include "GravitySession.h"

#include <new>
#include <stdio.h>

#include "GravityLevelLoader.h"
#include "GravityPhysics.h"
#include "../assets/GravityLevels.h"
#include "../../../Hardware.h"

GravitySession::GravitySession(TFT_eSPI& target, int width, int height)
  : target(target), width(width), height(height),
    renderer(target, width, height), levelLoader(NULL), physics(NULL),
    state(ERROR), lastPhysicsAt(0), lastRenderAt(0), stateDeadline(0),
    elapsedMs(0), simulationMs(0), pressedKeys(0), suppressedKeys(0),
    currentSet(0), currentTrack(0), timing(false),
    coastPhysics(false), wheelieFinish(false), renderRequested(true),
    paused(false), deadlineRemaining(0), appliedPerspective(true)
{
  initialize(gravityLevelsMrg, gravityLevelsMrgSize, millis());
}

#ifdef WIPHONE_TEST_HARNESS
GravitySession::GravitySession(TFT_eSPI& target, int width, int height,
                               const uint8_t* levelData, size_t levelSize,
                               uint32_t logicalNow)
  : target(target), width(width), height(height),
    renderer(target, width, height), levelLoader(NULL), physics(NULL),
    state(ERROR), lastPhysicsAt(0), lastRenderAt(0), stateDeadline(0),
    elapsedMs(0), simulationMs(0), pressedKeys(0), suppressedKeys(0),
    currentSet(0), currentTrack(0), timing(false),
    coastPhysics(false), wheelieFinish(false), renderRequested(true),
    paused(false), deadlineRemaining(0), appliedPerspective(true)
{
  initialize(levelData, levelSize, logicalNow);
}
#endif

void GravitySession::initialize(const uint8_t* levelData, size_t levelSize,
                                uint32_t logicalNow)
{
  lastPhysicsAt = logicalNow;
  try {
    levelLoader = new (std::nothrow) GravityLevelLoader(levelData, levelSize);
    if (levelLoader == NULL || !levelLoader->isReady()) {
      return;
    }

    physics = new (std::nothrow) GravityPhysics(levelLoader);
    if (physics == NULL) {
      return;
    }
    GravityLevelLoader::isEnabledPerspective = settings.perspective;
    GravityLevelLoader::isEnabledShadows = settings.shadows;
    physics->setMode(1);
    physics->setMinimalScreenWH(width < height ? width : height);
    physics->setEnableLookAhead(settings.lookAhead);
    physics->method_22((settings.bikeSprite ? 1 : 0) |
                      (settings.driverSprite ? 2 : 0));
    if (!startLevel(0, 0, 0, logicalNow)) {
      return;
    }
  } catch (...) {
    delete physics;
    physics = NULL;
    delete levelLoader;
    levelLoader = NULL;
    state = ERROR;
  }
}

GravitySession::~GravitySession()
{
  delete physics;
  delete levelLoader;
}

bool GravitySession::isReady() const
{
  return state != ERROR && physics != NULL && levelLoader != NULL;
}

bool GravitySession::startLevel(int set, int track, int league, uint32_t now)
{
  if (levelLoader == NULL || physics == NULL || league < 0 || league >= 4 ||
      set < 0 || set >= static_cast<int>(levelLoader->levelNames.size()) ||
      track < 0 ||
      track >= static_cast<int>(levelLoader->levelNames[set].size())) {
    return false;
  }
  GravityLevelLoader::isEnabledPerspective = settings.perspective;
  try {
    if (levelLoader->method_88(set, track) != track ||
        !levelLoader->isReady()) {
      state = ERROR;
      renderRequested = true;
      return false;
    }
  } catch (...) {
    state = ERROR;
    renderRequested = true;
    return false;
  }
  currentSet = set;
  currentTrack = track;
  physics->setMotoLeague(league);
  restart(now);
  return true;
}

int GravitySession::levelCount(int set) const
{
  if (levelLoader == NULL || set < 0 ||
      set >= static_cast<int>(levelLoader->levelNames.size())) {
    return 0;
  }
  return static_cast<int>(levelLoader->levelNames[set].size());
}

const char* GravitySession::levelName(int set, int track) const
{
  if (levelLoader == NULL || set < 0 ||
      set >= static_cast<int>(levelLoader->levelNames.size()) ||
      track < 0 ||
      track >= static_cast<int>(levelLoader->levelNames[set].size())) {
    return "---";
  }
  return levelLoader->levelNames[set][track].c_str();
}

uint32_t GravitySession::getElapsedMs() const
{
  return elapsedMs;
}

void GravitySession::pressKey(uint32_t keyMask, uint32_t now)
{
  if (paused) {
    return;
  }
  if (state == CRASHED &&
      static_cast<int32_t>(now - stateDeadline) >= 0) {
    restart(now);
  }
  if (state == PLAYING) {
    suppressedKeys &= ~keyMask;
    pressedKeys |= keyMask;
  }
}

void GravitySession::prepareRide(uint32_t now, uint32_t heldKeys)
{
  lastPhysicsAt = now;
  pressedKeys = 0;
  suppressedKeys = heldKeys;
}

GravitySession::State GravitySession::getState() const
{
  return state;
}

void GravitySession::restart(uint32_t now)
{
  if (physics == NULL) {
    state = ERROR;
    renderRequested = true;
    return;
  }
  physics->resetSmth(true);
  appliedPerspective = true;
  if (!settings.perspective) {
    physics->method_26(false);
    appliedPerspective = false;
  }
  GravityLevelLoader::isEnabledPerspective = settings.perspective;
  physics->method_53();
  state = PLAYING;
  elapsedMs = 0;
  simulationMs = 0;
  pressedKeys = 0;
  timing = false;
  coastPhysics = false;
  wheelieFinish = false;
  stateDeadline = 0;
  deadlineRemaining = 0;
  paused = false;
  lastPhysicsAt = now;
  renderRequested = true;
}

void GravitySession::pause(uint32_t now)
{
  if (paused) {
    return;
  }
  deadlineRemaining = 0;
  if (state == CRASHED || state == FINISHING) {
    int32_t remaining = static_cast<int32_t>(stateDeadline - now);
    if (remaining > 0) {
      deadlineRemaining = static_cast<uint32_t>(remaining);
    }
  }
  pressedKeys = 0;
  paused = true;
  renderRequested = true;
}

void GravitySession::resume(uint32_t now)
{
  if (!paused) {
    return;
  }
  if (appliedPerspective != settings.perspective && physics != NULL) {
    physics->method_26(settings.perspective);
    GravityLevelLoader::isEnabledPerspective = settings.perspective;
    appliedPerspective = settings.perspective;
  }
  paused = false;
  lastPhysicsAt = now;
  if (state == CRASHED || state == FINISHING) {
    stateDeadline = now + deadlineRemaining;
  }
  deadlineRemaining = 0;
  renderRequested = true;
}

bool GravitySession::isPaused() const
{
  return paused;
}

void GravitySession::setSettings(const Settings& value)
{
  Settings next = value;
  if (next.keyset < KEYSET_1 || next.keyset > KEYSET_3) {
    next.keyset = KEYSET_1;
  }

  if (!paused && physics != NULL &&
      appliedPerspective != next.perspective) {
    physics->method_26(next.perspective);
    GravityLevelLoader::isEnabledPerspective = next.perspective;
    appliedPerspective = next.perspective;
  } else if (physics == NULL) {
    GravityLevelLoader::isEnabledPerspective = next.perspective;
    appliedPerspective = next.perspective;
  }
  GravityLevelLoader::isEnabledShadows = next.shadows;
  if (physics != NULL) {
    physics->setEnableLookAhead(next.lookAhead);
    physics->method_22((next.bikeSprite ? 1 : 0) |
                      (next.driverSprite ? 2 : 0));
  }
  settings = next;
  renderRequested = true;
}

const GravitySession::Settings& GravitySession::getSettings() const
{
  return settings;
}

void GravitySession::decodeHeldKeys(uint32_t heldKeys, int& vertical,
                                    int& horizontal) const
{
  uint32_t accelerateKeys = WIPHONE_KEY_MASK_UP | WIPHONE_KEY_MASK_2;
  uint32_t brakeKeys = WIPHONE_KEY_MASK_DOWN | WIPHONE_KEY_MASK_8;
  uint32_t leanBackKeys = WIPHONE_KEY_MASK_LEFT;
  uint32_t leanForwardKeys = WIPHONE_KEY_MASK_RIFHT;

  if (settings.keyset == KEYSET_2) {
    accelerateKeys |= WIPHONE_KEY_MASK_1;
    brakeKeys |= WIPHONE_KEY_MASK_4;
    leanBackKeys |= WIPHONE_KEY_MASK_5;
    leanForwardKeys |= WIPHONE_KEY_MASK_6;
  } else if (settings.keyset == KEYSET_3) {
    accelerateKeys |= WIPHONE_KEY_MASK_3;
    brakeKeys |= WIPHONE_KEY_MASK_6;
    leanBackKeys |= WIPHONE_KEY_MASK_4;
    leanForwardKeys |= WIPHONE_KEY_MASK_5;
  } else {
    accelerateKeys |= WIPHONE_KEY_MASK_1 | WIPHONE_KEY_MASK_3;
    brakeKeys |= WIPHONE_KEY_MASK_5 | WIPHONE_KEY_MASK_7 |
                 WIPHONE_KEY_MASK_9;
    leanBackKeys |= WIPHONE_KEY_MASK_1 | WIPHONE_KEY_MASK_4 |
                    WIPHONE_KEY_MASK_7;
    leanForwardKeys |= WIPHONE_KEY_MASK_3 | WIPHONE_KEY_MASK_6 |
                       WIPHONE_KEY_MASK_9;
  }

  vertical = 0;
  horizontal = 0;
  if (heldKeys & accelerateKeys) {
    ++vertical;
  }
  if (heldKeys & brakeKeys) {
    --vertical;
  }
  if (heldKeys & leanForwardKeys) {
    ++horizontal;
  }
  if (heldKeys & leanBackKeys) {
    --horizontal;
  }
}

int GravitySession::advancePhysicsStep(int vertical, int horizontal,
                                       uint32_t now)
{
  State stepState = state;
  if (stepState != FINISHING && timing) {
    elapsedMs += PHYSICS_PERIOD_MS;
  }
  physics->method_30(vertical, horizontal);
  int result = physics->updatePhysics();
  simulationMs += PHYSICS_PERIOD_MS;
  physics->method_53();

  if (stepState == FINISHING) {
    if (result == 5) {
      coastPhysics = false;
    }
    return result;
  }

  if (result == 4) {
    elapsedMs = 0;
    timing = false;
  } else {
    if (result == 2 && elapsedMs >= 10) {
      elapsedMs -= 10;
    }
    timing = true;
  }

  switch (result) {
  case 0:
  case 4:
    break;
  case 1:
  case 2:
    state = FINISHING;
    stateDeadline = now + 1000;
    coastPhysics = true;
    wheelieFinish = !physics->field_69;
    timing = false;
    renderRequested = true;
    break;
  case 3:
    if (state != CRASHED) {
      state = CRASHED;
      stateDeadline = now + 3000;
      coastPhysics = true;
      renderRequested = true;
    }
    break;
  case 5: {
    uint32_t hardDeadline = now + 1000;
    if (state != CRASHED) {
      state = CRASHED;
      stateDeadline = hardDeadline;
    } else if (static_cast<int32_t>(stateDeadline - hardDeadline) > 0) {
      stateDeadline = hardDeadline;
    }
    coastPhysics = false;
    timing = false;
    renderRequested = true;
    break;
  }
  default:
    state = ERROR;
    coastPhysics = false;
    timing = false;
    renderRequested = true;
    break;
  }
  return result;
}

bool GravitySession::update(uint32_t now, uint32_t heldKeys)
{
  if (!isReady() || paused) {
    return renderRequested;
  }

  if (state == CRASHED && static_cast<int32_t>(now - stateDeadline) >= 0) {
    restart(now);
  } else if (state == FINISHING &&
             static_cast<int32_t>(now - stateDeadline) >= 0) {
    state = FINISHED;
    coastPhysics = false;
    renderRequested = true;
  }

  suppressedKeys &= heldKeys;
  uint32_t activeKeys = heldKeys & ~suppressedKeys;
  int steps = 0;
  while ((state == PLAYING ||
          ((state == CRASHED || state == FINISHING) && coastPhysics)) &&
         static_cast<uint32_t>(now - lastPhysicsAt) >= PHYSICS_PERIOD_MS &&
         steps < MAX_CATCH_UP_STEPS) {
    int vertical;
    int horizontal;
    decodeHeldKeys(activeKeys | pressedKeys, vertical, horizontal);
    pressedKeys = 0;

    advancePhysicsStep(vertical, horizontal, now);
    lastPhysicsAt += PHYSICS_PERIOD_MS;
    ++steps;
  }

  if (steps == MAX_CATCH_UP_STEPS &&
      static_cast<uint32_t>(now - lastPhysicsAt) >= PHYSICS_PERIOD_MS) {
    lastPhysicsAt = now;
  }
  if (static_cast<uint32_t>(now - lastRenderAt) >= RENDER_PERIOD_MS) {
    renderRequested = true;
  }
  return renderRequested;
}

#ifdef WIPHONE_TEST_HARNESS
bool GravitySession::stepForBenchmark(int vertical, int horizontal,
                                      uint32_t logicalNow, int& result)
{
  if (!isReady() || paused || state != PLAYING) {
    return false;
  }
  result = advancePhysicsStep(vertical, horizontal, logicalNow);
  lastPhysicsAt = logicalNow;
  return true;
}

uint32_t GravitySession::getSimulationMsForBenchmark() const
{
  return simulationMs;
}

void GravitySession::getSnapshotForBenchmark(int& progress, int& cameraX,
                                             int& cameraY) const
{
  if (physics == NULL) {
    progress = 0;
    cameraX = 0;
    cameraY = 0;
    return;
  }
  progress = physics->method_52();
  cameraX = physics->getCamPosX();
  cameraY = physics->getCamPosY();
}

uint32_t GravitySession::physicsPeriodForBenchmark()
{
  return PHYSICS_PERIOD_MS;
}

uint32_t GravitySession::renderPeriodForBenchmark()
{
  return RENDER_PERIOD_MS;
}
#endif

void GravitySession::render(uint32_t now)
{
  if (!isReady()) {
    target.fillScreen(TFT_WHITE);
    target.setTextColor(TFT_RED, TFT_WHITE);
    target.setTextDatum(TC_DATUM);
    target.drawString("Gravity Defied", width / 2, height / 2 - 18, 2);
    target.drawString("level data error", width / 2, height / 2 + 4, 2);
    renderRequested = false;
    lastRenderAt = now;
    return;
  }

  renderer.setAnimationTime(simulationMs);
  physics->setMotoComponents();
  renderer.dx = -physics->getCamPosX() + width / 2;
  renderer.dy = physics->getCamPosY() + height / 2;
  physics->setRenderMinMaxX(-renderer.dx, -renderer.dx + width);
  physics->renderGame(&renderer);
  drawOverlay();
  renderRequested = false;
  lastRenderAt = now;
}

void GravitySession::drawOverlay()
{
  char timeText[20];
  unsigned seconds = elapsedMs / 1000;
  unsigned hundredths = (elapsedMs % 1000) / 10;
  snprintf(timeText, sizeof(timeText), "%u:%02u.%02u",
           seconds / 60, seconds % 60, hundredths);

  target.fillRect(0, 0, width, 21, TFT_WHITE);
  target.setTextDatum(TL_DATUM);
  target.setTextColor(TFT_BLACK, TFT_WHITE);
  target.drawString(levelName(currentSet, currentTrack), 3, 2, 2);
  target.setTextDatum(TR_DATUM);
  target.drawString(timeText, width - 3, 2, 2);

  int progress = physics->method_52();
  if (progress < 0) {
    progress = 0;
  } else if (progress > 65536) {
    progress = 65536;
  }
  int progressWidth = static_cast<int>(
      (static_cast<int64_t>(width) * progress) >> 16);
  target.fillRect(0, 18, progressWidth, 3, TFT_DARKGREEN);

  target.setTextDatum(BC_DATUM);
  if (state == CRASHED) {
    target.setTextColor(TFT_RED, TFT_WHITE);
    target.drawString("Crashed", width / 2, height - 3, 2);
  } else if (state == FINISHING) {
    target.setTextColor(TFT_DARKGREEN, TFT_WHITE);
    target.drawString(wheelieFinish ? "Wheelie!" : "Finished",
                      width / 2, height - 3, 2);
  } else if (state == FINISHED) {
    target.setTextColor(TFT_DARKGREEN, TFT_WHITE);
    target.drawString("OK: next  Back: levels", width / 2, height - 3, 1);
  } else {
    target.setTextColor(TFT_DARKGREY, TFT_WHITE);
    const char* controls = settings.keyset == KEYSET_2
        ? "2/8 gas-brake 5/6 lean"
        : (settings.keyset == KEYSET_3
            ? "2/8 gas-brake 4/5 lean"
            : "2/8 gas-brake 4/6 lean");
    target.drawString(controls, width / 2, height - 3, 1);
  }
}
