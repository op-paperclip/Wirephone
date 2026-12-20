#include "DoomRuntime.h"

#include <Arduino.h>
#include <string.h>

#include "DoomBuildConfig.h"
#include "DoomPlatform.h"
#include "RawWadVfs.h"
#include "../display/FullScreenDmaTransfer.h"

extern "C" {
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "soc/soc_memory_layout.h"

void D_DoomMain(void);
void D_DoomStep(void);
}

namespace {

const size_t FRAMEBUFFER_BYTES = 320u * 240u * 2u;
const size_t FRAMEBUFFER_GUARD_BYTES = 256u;
const size_t FRAMEBUFFER_ALLOCATION_BYTES =
    FRAMEBUFFER_BYTES + FRAMEBUFFER_GUARD_BYTES * 2u;
const uint8_t FRAMEBUFFER_GUARD_VALUE = 0xA5u;
const size_t COEXISTENCE_RESERVE_BYTES = 8u * 1024u;
const uint32_t TASK_STACK_BYTES = 16u * 1024u;
const UBaseType_t TASK_PRIORITY = 10;
const BaseType_t TASK_CORE = 1;
const TickType_t MAIN_LOOP_SERVICE_DELAY =
    pdMS_TO_TICKS(5) > 0 ? pdMS_TO_TICKS(5) : 1;
const uint32_t START_TIMEOUT_MS = 20000;

enum RuntimeEventType : uint8_t {
  RUNTIME_READY,
  RUNTIME_STOPPED,
  RUNTIME_FATAL
};

struct RuntimeEvent {
  RuntimeEventType type;
};

TaskHandle_t taskHandle = NULL;
QueueHandle_t eventQueue = NULL;
uint8_t* doomScreenAllocation = NULL;
uint8_t* doomScreen = NULL;
volatile bool stopRequested = false;
volatile bool taskAtBoundary = false;
bool prepared = false;
bool initialized = false;
bool running = false;
bool failed = false;
char fatalMessage[160];
size_t taskStackFree = 0;

bool decodeSha256(const char* text, uint8_t output[32])
{
  if (text == NULL || strlen(text) != 64) {
    return false;
  }
  for (size_t index = 0; index < 32; ++index) {
    uint8_t value = 0;
    for (int digit = 0; digit < 2; ++digit) {
      char character = text[index * 2 + digit];
      uint8_t nibble;
      if (character >= '0' && character <= '9') {
        nibble = static_cast<uint8_t>(character - '0');
      } else if (character >= 'a' && character <= 'f') {
        nibble = static_cast<uint8_t>(character - 'a' + 10);
      } else {
        return false;
      }
      value = static_cast<uint8_t>((value << 4) | nibble);
    }
    output[index] = value;
  }
  return true;
}

void destroyTaskResources()
{
  if (taskHandle != NULL) {
    vTaskDelete(taskHandle);
    taskHandle = NULL;
  }
  if (eventQueue != NULL) {
    vQueueDelete(eventQueue);
    eventQueue = NULL;
  }
  running = false;
  stopRequested = false;
  taskAtBoundary = false;
}

} // namespace

bool DoomRuntime::prepare(const char*& error)
{
  if (prepared) {
    error = NULL;
    return true;
  }
  if (failed) {
    error = fatalMessage;
    return false;
  }

  static_assert(sizeof(StackType_t) == 1,
                "Arduino-ESP32 1.0.5 task stacks must be byte based");
  doomScreenAllocation = static_cast<uint8_t*>(heap_caps_malloc(
      FRAMEBUFFER_ALLOCATION_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (doomScreenAllocation == NULL ||
      !esp_ptr_external_ram(doomScreenAllocation)) {
    if (doomScreenAllocation != NULL) {
      heap_caps_free(doomScreenAllocation);
      doomScreenAllocation = NULL;
    }
    error = "DOOM_FRAMEBUFFER_MEMORY";
    return false;
  }
  memset(doomScreenAllocation, FRAMEBUFFER_GUARD_VALUE,
         FRAMEBUFFER_ALLOCATION_BYTES);
  doomScreen = doomScreenAllocation + FRAMEBUFFER_GUARD_BYTES;
  memset(doomScreen, 0, FRAMEBUFFER_BYTES);

  WiPhoneDoom::RawWadVfs::Config config = {
    WIPHONE_DOOM_APP_PARTITION_ADDRESS,
    WIPHONE_DOOM_APP_PARTITION_SIZE,
    WIPHONE_DOOM_WAD_ADDRESS,
    WIPHONE_DOOM_WAD_SIZE,
    { 0 }
  };
  if (!decodeSha256(WIPHONE_DOOM_WAD_SHA256, config.wadSha256)) {
    heap_caps_free(doomScreenAllocation);
    doomScreenAllocation = NULL;
    doomScreen = NULL;
    error = "DOOM_WAD_CONFIG";
    return false;
  }
  if (!WiPhoneDoom::RawWadVfs::mount(config, error)) {
    heap_caps_free(doomScreenAllocation);
    doomScreenAllocation = NULL;
    doomScreen = NULL;
    return false;
  }

  prepared = true;
  error = NULL;
  return true;
}

bool DoomRuntime::start(const char*& error)
{
  if (running) {
    error = NULL;
    return true;
  }
  if (taskHandle != NULL || eventQueue != NULL) {
    error = "DOOM_TASK_STATE";
    return false;
  }
  if (!prepare(error)) {
    return false;
  }

  eventQueue = xQueueCreate(2, sizeof(RuntimeEvent));
  if (eventQueue == NULL) {
    error = "DOOM_EVENT_MEMORY";
    return false;
  }

  stopRequested = false;
  taskAtBoundary = false;
  WiPhoneDoomPlatformResume();
  if (xTaskCreatePinnedToCore(taskEntry, "doom", TASK_STACK_BYTES, NULL,
                              TASK_PRIORITY, &taskHandle, TASK_CORE) != pdPASS) {
    taskHandle = NULL;
    vQueueDelete(eventQueue);
    eventQueue = NULL;
    WiPhoneDoomPlatformPause();
    error = "DOOM_TASK_MEMORY";
    return false;
  }

  RuntimeEvent event;
  if (xQueueReceive(eventQueue, &event, pdMS_TO_TICKS(START_TIMEOUT_MS)) !=
      pdTRUE) {
    failed = true;
    strncpy(fatalMessage, "DOOM_START_TIMEOUT", sizeof(fatalMessage) - 1);
    fatalMessage[sizeof(fatalMessage) - 1] = '\0';
    destroyTaskResources();
    WiPhoneDoomPlatformPause();
    error = fatalMessage;
    return false;
  }
  if (event.type != RUNTIME_READY) {
    destroyTaskResources();
    WiPhoneDoomPlatformPause();
    error = failed ? fatalMessage : "DOOM_START_PROTOCOL";
    return false;
  }

  running = true;
  error = NULL;
  return true;
}

bool DoomRuntime::stop(uint32_t timeoutMs, const char*& error)
{
  if (taskHandle == NULL) {
    running = false;
    error = failed ? fatalMessage : NULL;
    return !failed;
  }

  if (!taskAtBoundary) {
    stopRequested = true;
    RuntimeEvent event;
    if (xQueueReceive(eventQueue, &event, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
      failed = true;
      strncpy(fatalMessage, "DOOM_STOP_TIMEOUT", sizeof(fatalMessage) - 1);
      fatalMessage[sizeof(fatalMessage) - 1] = '\0';
      error = fatalMessage;
      return false;
    }
    if (event.type == RUNTIME_FATAL) {
      taskAtBoundary = true;
    } else if (event.type != RUNTIME_STOPPED) {
      failed = true;
      strncpy(fatalMessage, "DOOM_STOP_PROTOCOL", sizeof(fatalMessage) - 1);
      fatalMessage[sizeof(fatalMessage) - 1] = '\0';
      error = fatalMessage;
      return false;
    }
  }

  destroyTaskResources();
  WiPhoneDoomPlatformPause();
  error = failed ? fatalMessage : NULL;
  return !failed;
}

bool DoomRuntime::isRunning()
{
  return running;
}

bool DoomRuntime::isStopped()
{
  return taskHandle == NULL;
}

bool DoomRuntime::hasFailed()
{
  return failed;
}

const char* DoomRuntime::failure()
{
  return failed ? fatalMessage : NULL;
}

uint8_t* DoomRuntime::screen()
{
  return doomScreen;
}

bool DoomRuntime::framebufferGuardsValid()
{
  if (doomScreenAllocation == NULL || doomScreen == NULL) {
    return false;
  }
  for (size_t index = 0; index < FRAMEBUFFER_GUARD_BYTES; ++index) {
    if (doomScreenAllocation[index] != FRAMEBUFFER_GUARD_VALUE ||
        doomScreen[FRAMEBUFFER_BYTES + index] != FRAMEBUFFER_GUARD_VALUE) {
      return false;
    }
  }
  return true;
}

size_t DoomRuntime::stackFree()
{
  if (taskHandle != NULL) {
    return static_cast<size_t>(uxTaskGetStackHighWaterMark(taskHandle)) *
           sizeof(StackType_t);
  }
  return taskStackFree;
}

void DoomRuntime::taskEntry(void*)
{
  if (!fullScreenDmaReserveCoexistenceMemory(COEXISTENCE_RESERVE_BYTES)) {
    reportFatal("DOOM_COEXISTENCE_MEMORY");
  }

  if (!initialized) {
    WiPhoneDoomPlatformConfigure();
    D_DoomMain();
    initialized = true;
  }

  RuntimeEvent ready = { RUNTIME_READY };
  xQueueSend(eventQueue, &ready, portMAX_DELAY);
  for (;;) {
    if (stopRequested) {
      taskStackFree = static_cast<size_t>(uxTaskGetStackHighWaterMark(NULL)) *
                      sizeof(StackType_t);
      taskAtBoundary = true;
      RuntimeEvent stopped = { RUNTIME_STOPPED };
      xQueueSend(eventQueue, &stopped, portMAX_DELAY);
      for (;;) {
        vTaskSuspend(NULL);
      }
    }
    D_DoomStep();
    vTaskDelay(MAIN_LOOP_SERVICE_DELAY);
  }
}

void DoomRuntime::reportFatal(const char* message)
{
  size_t index = 0;
  if (message != NULL) {
    while (message[index] != '\0' && index + 1 < sizeof(fatalMessage)) {
      char character = message[index];
      fatalMessage[index] = character == '\r' || character == '\n'
          ? ' ' : character;
      ++index;
    }
  }
  if (index == 0) {
    memcpy(fatalMessage, "DOOM_FATAL", sizeof("DOOM_FATAL"));
  } else {
    fatalMessage[index] = '\0';
  }
  failed = true;
  running = false;
  taskAtBoundary = true;
  if (eventQueue != NULL) {
    RuntimeEvent event = { RUNTIME_FATAL };
    xQueueSend(eventQueue, &event, portMAX_DELAY);
  }
  for (;;) {
    vTaskSuspend(NULL);
  }
}

extern "C" uint8_t* WiPhoneDoomScreenBuffer(void)
{
  return DoomRuntime::screen();
}

extern "C" void WiPhoneDoomReportFatal(const char* message)
{
  DoomRuntime::reportFatal(message);
}
