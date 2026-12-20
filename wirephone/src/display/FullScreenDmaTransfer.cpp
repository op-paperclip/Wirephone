/*
 * Bounded reusable full-screen SPI DMA transfer pipeline.
 */
#include "../../config.h"
#include "FullScreenDmaTransfer.h"

#include <SD.h>
#include <SPI.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "../../Hardware.h"
#include "../TFT_eSPI/TFT_eSPI.h"

namespace {

const size_t DMA_CHUNK_BYTES = 4092;
static_assert(DMA_CHUNK_BYTES % sizeof(uint32_t) == 0,
              "indexed conversion requires pixel-pair DMA chunks");
const int DMA_CHANNEL = 1;
const uint32_t WORKER_STACK_BYTES = 4096;
const UBaseType_t WORKER_PRIORITY = 3;
const BaseType_t WORKER_CORE = 0;
const TickType_t SPI_TRANSACTION_TIMEOUT = pdMS_TO_TICKS(2000);
// 80 MHz is out of reach for this ST7789: it corrupted the panel's address
// state mid-frame and could leave it white while DMA still reported success.
// Reject anything above the proven 40 MHz rather than let a caller re-enable it.
const uint32_t MAX_SPI_CLOCK_HZ = 40000000u;

bool orphanSdRestorePending = false;
uint32_t orphanSdRestoreRetryAtMs = 0;
bool dmaFaultLatched = false;
uint8_t* sharedDmaBuffers[2] = { NULL, NULL };
uint8_t* coexistenceMemoryReserve = NULL;
size_t coexistenceMemoryReserveBytes = 0;

enum PipelineError {
  PIPELINE_OK = 0,
  PIPELINE_NO_DMA_MEMORY = -1001,
  PIPELINE_BUS_INIT = -1002,
  PIPELINE_DEVICE_INIT = -1003,
  PIPELINE_TRANSFER = -1004,
  PIPELINE_TIMEOUT = -1005,
  PIPELINE_PROTOCOL = -1006,
  PIPELINE_DEVICE_REMOVE = -1007,
  PIPELINE_BUS_FREE = -1008,
  PIPELINE_SPI_RESTORE = -1009,
  PIPELINE_STOP_QUEUE = -1010,
  PIPELINE_STOP_TIMEOUT = -1011,
  PIPELINE_BUS_OWNED = -1012
};

void lcdDcCallback(spi_transaction_t* transaction)
{
  gpio_set_level(static_cast<gpio_num_t>(TFT_DC),
                 transaction->user != NULL ? 1 : 0);
}

esp_err_t transmitInline(spi_device_handle_t device, bool data,
                         const uint8_t* bytes, size_t length)
{
  spi_transaction_t transaction;
  memset(&transaction, 0, sizeof(transaction));
  transaction.flags = SPI_TRANS_USE_TXDATA;
  transaction.length = length * 8u;
  transaction.user = data ? reinterpret_cast<void*>(1) : NULL;
  memcpy(transaction.tx_data, bytes, length);

  esp_err_t status = spi_device_queue_trans(
      device, &transaction, SPI_TRANSACTION_TIMEOUT);
  if (status != ESP_OK) {
    return status;
  }

  spi_transaction_t* completed = NULL;
  status = spi_device_get_trans_result(
      device, &completed, SPI_TRANSACTION_TIMEOUT);
  if (status != ESP_OK) {
    return status;
  }
  return completed == &transaction ? ESP_OK : ESP_FAIL;
}

esp_err_t setFullScreenWindow(spi_device_handle_t device,
                              uint16_t width, uint16_t height)
{
  static const uint8_t CASET = 0x2A;
  static const uint8_t PASET = 0x2B;
  static const uint8_t RAMWR = 0x2C;
  const uint16_t lastColumn = static_cast<uint16_t>(width - 1u);
  const uint16_t lastRow = static_cast<uint16_t>(height - 1u);
  const uint8_t columnRange[] = {
    0x00, 0x00,
    static_cast<uint8_t>(lastColumn >> 8),
    static_cast<uint8_t>(lastColumn)
  };
  const uint8_t rowRange[] = {
    0x00, 0x00,
    static_cast<uint8_t>(lastRow >> 8),
    static_cast<uint8_t>(lastRow)
  };

  esp_err_t status = transmitInline(device, false, &CASET, 1);
  if (status == ESP_OK) {
    status = transmitInline(device, true, columnRange, sizeof(columnRange));
  }
  if (status == ESP_OK) {
    status = transmitInline(device, false, &PASET, 1);
  }
  if (status == ESP_OK) {
    status = transmitInline(device, true, rowRange, sizeof(rowRange));
  }
  if (status == ESP_OK) {
    status = transmitInline(device, false, &RAMWR, 1);
  }
  return status;
}

void fillDmaBuffer(uint8_t* destination, const uint8_t* source,
                   size_t outputOffset, size_t outputLength,
                   const uint16_t* palette)
{
  if (palette == NULL) {
    memcpy(destination, source + outputOffset, outputLength);
    return;
  }

  const uint8_t* indexed = source + outputOffset / sizeof(uint16_t);
  uint32_t* pixels = reinterpret_cast<uint32_t*>(destination);
  const size_t pixelCount = outputLength / sizeof(uint16_t);
  for (size_t offset = 0; offset < pixelCount; offset += 2u) {
    *pixels++ = static_cast<uint32_t>(palette[indexed[offset]]) |
                (static_cast<uint32_t>(palette[indexed[offset + 1u]]) << 16);
  }
}

esp_err_t transmitPixels(spi_device_handle_t device, const uint8_t* source,
                         size_t outputLength, const uint16_t* palette,
                         uint8_t* dmaBuffers[2])
{
  spi_transaction_t transactions[2];
  memset(transactions, 0, sizeof(transactions));

  size_t offset = 0;
  int queued = 0;
  esp_err_t firstError = ESP_OK;
  bool queueMore = true;

  for (int slot = 0; slot < 2 && offset < outputLength; ++slot) {
    size_t chunk = outputLength - offset;
    if (chunk > DMA_CHUNK_BYTES) {
      chunk = DMA_CHUNK_BYTES;
    }
    fillDmaBuffer(dmaBuffers[slot], source, offset, chunk, palette);
    transactions[slot].length = chunk * 8u;
    transactions[slot].tx_buffer = dmaBuffers[slot];
    transactions[slot].user = reinterpret_cast<void*>(1);
    esp_err_t status = spi_device_queue_trans(
        device, &transactions[slot], SPI_TRANSACTION_TIMEOUT);
    if (status != ESP_OK) {
      firstError = status;
      queueMore = false;
      break;
    }
    offset += chunk;
    ++queued;
  }

  while (queued > 0) {
    spi_transaction_t* completed = NULL;
    esp_err_t status = spi_device_get_trans_result(
        device, &completed, SPI_TRANSACTION_TIMEOUT);
    if (status != ESP_OK) {
      return status;
    }
    if (completed != &transactions[0] && completed != &transactions[1]) {
      return ESP_FAIL;
    }

    --queued;
    if (!queueMore || offset >= outputLength) {
      continue;
    }

    int slot = completed == &transactions[0] ? 0 : 1;
    size_t chunk = outputLength - offset;
    if (chunk > DMA_CHUNK_BYTES) {
      chunk = DMA_CHUNK_BYTES;
    }
    fillDmaBuffer(dmaBuffers[slot], source, offset, chunk, palette);
    memset(&transactions[slot], 0, sizeof(transactions[slot]));
    transactions[slot].length = chunk * 8u;
    transactions[slot].tx_buffer = dmaBuffers[slot];
    transactions[slot].user = reinterpret_cast<void*>(1);
    status = spi_device_queue_trans(
        device, &transactions[slot], SPI_TRANSACTION_TIMEOUT);
    if (status != ESP_OK) {
      if (firstError == ESP_OK) {
        firstError = status;
      }
      queueMore = false;
      continue;
    }
    offset += chunk;
    ++queued;
  }

  return firstError;
}

int cleanupDisplayBus(spi_device_handle_t device, bool busInitialized,
                      bool restorationAllowed)
{
  int cleanupError = restorationAllowed
      ? PIPELINE_OK : PIPELINE_BUS_OWNED;
  bool rawBusReleased = restorationAllowed;

  if (device != NULL) {
    esp_err_t status = spi_bus_remove_device(device);
    if (status != ESP_OK) {
      cleanupError = PIPELINE_DEVICE_REMOVE;
      rawBusReleased = false;
    }
  }
  if (busInitialized) {
    if (!rawBusReleased) {
      // The device still belongs to the raw bus, so freeing it is unsafe.
    } else if (spi_bus_free(VSPI_HOST) != ESP_OK) {
      cleanupError = PIPELINE_BUS_FREE;
      rawBusReleased = false;
    }
  }

  if (rawBusReleased) {
    // Keep the two DMA chunks reserved so later apps can reuse contiguous
    // internal memory after a renderer has fragmented the general heap.
    if (SPI.bus() != NULL) {
      cleanupError = PIPELINE_SPI_RESTORE;
    } else {
      digitalWrite(TFT_CS, TFT_CS_DESEL);
      pinMode(TFT_CS, OUTPUT);
      SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, -1);
      if (SPI.bus() == NULL) {
        cleanupError = PIPELINE_SPI_RESTORE;
      }
    }
  }

  return cleanupError;
}

} // namespace

bool fullScreenDmaReserveCoexistenceMemory(size_t bytes)
{
  if (coexistenceMemoryReserve != NULL) {
    return coexistenceMemoryReserveBytes >= bytes;
  }
  coexistenceMemoryReserve = static_cast<uint8_t*>(heap_caps_malloc(
      bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (coexistenceMemoryReserve == NULL) {
    coexistenceMemoryReserveBytes = 0;
    return false;
  }
  coexistenceMemoryReserveBytes = bytes;
  return true;
}

FullScreenDmaTransfer::FullScreenDmaTransfer()
  : commandQueue(NULL), resultQueue(NULL), taskHandle(NULL),
    frameWidth(240), frameHeight(320),
    frameBytes(240u * 320u * sizeof(uint16_t)),
    active(false), busy(false), failed(false), terminalReceived(false),
    stopSent(false), terminalError(PIPELINE_OK),
    terminalCleanupError(PIPELINE_OK), spiClockHz(SPI_FREQUENCY),
    lastCompletedAt(0), poisoned(false),
    sdWasMounted(false), sdUnmounted(false), sdRestorePending(false),
    sdRestoreRetryAtMs(0)
{
  memset(indexedPalette, 0, sizeof(indexedPalette));
}

FullScreenDmaTransfer::~FullScreenDmaTransfer()
{
  const char* ignoredError = NULL;
  if (taskHandle != NULL && !end(ignoredError) && taskHandle != NULL) {
    // The worker no longer dereferences this object after taskEntry enters
    // worker(). Keep its queues/task allocated and require a reboot rather
    // than blocking destruction or freeing live RTOS state.
    poisoned = true;
    dmaFaultLatched = true;
  }
  if ((sdUnmounted || sdRestorePending) && !poisoned) {
    restoreSd(ignoredError);
  }
  if (sdRestorePending && !poisoned) {
    orphanSdRestorePending = true;
    orphanSdRestoreRetryAtMs = sdRestoreRetryAtMs;
    sdRestorePending = false;
    sdRestoreRetryAtMs = 0;
  }
}

bool FullScreenDmaTransfer::begin(const char*& error)
{
  return begin(240, 320, SPI_FREQUENCY, error);
}

bool FullScreenDmaTransfer::begin(uint32_t clockHz, const char*& error)
{
  return begin(240, 320, clockHz, error);
}

bool FullScreenDmaTransfer::begin(uint16_t width, uint16_t height,
                                  uint32_t clockHz, const char*& error)
{
  if (poisoned || dmaFaultLatched) {
    error = "DMA_SPI_STATE";
    return false;
  }
  if (active || taskHandle != NULL || commandQueue != NULL ||
      resultQueue != NULL) {
    error = "DMA_BUSY";
    return false;
  }
  if (clockHz == 0 || clockHz > MAX_SPI_CLOCK_HZ) {
    error = "DMA_CLOCK";
    return false;
  }
  if (!((width == 240 && height == 320) ||
        (width == 320 && height == 240))) {
    error = "DMA_GEOMETRY";
    return false;
  }
  frameWidth = width;
  frameHeight = height;
  frameBytes = static_cast<size_t>(width) * height * sizeof(uint16_t);
  spiClockHz = clockHz;
  if (orphanSdRestorePending) {
    sdRestorePending = true;
    sdRestoreRetryAtMs = orphanSdRestoreRetryAtMs;
    orphanSdRestorePending = false;
    orphanSdRestoreRetryAtMs = 0;
  }
  if (sdUnmounted && !restoreSd(error)) {
    return false;
  }
  lastCompletedAt = 0;

  sdWasMounted = SD.cardType() != CARD_NONE;
  if (sdWasMounted) {
    sdRestorePending = false;
    SD.end();
    sdUnmounted = true;
  } else if (sdRestorePending) {
    // Preserve the pre-existing mount intent while the raw worker owns VSPI.
    sdWasMounted = true;
    sdUnmounted = true;
  }

  if (coexistenceMemoryReserve != NULL) {
    heap_caps_free(coexistenceMemoryReserve);
    coexistenceMemoryReserve = NULL;
    coexistenceMemoryReserveBytes = 0;
  }

  QueueHandle_t commands = xQueueCreate(1, sizeof(Command));
  QueueHandle_t results = xQueueCreate(2, sizeof(WorkerResult));
  commandQueue = commands;
  resultQueue = results;
  if (commands == NULL || results == NULL) {
    error = "DMA_QUEUE_MEMORY";
    resetResources();
    const char* restoreError = NULL;
    if (!restoreSd(restoreError)) {
      error = restoreError;
    }
    return false;
  }

  TaskHandle_t handle = NULL;
  BaseType_t created = xTaskCreatePinnedToCore(
      taskEntry, "lcd-dma", WORKER_STACK_BYTES, this,
      WORKER_PRIORITY, &handle, WORKER_CORE);
  if (created != pdPASS) {
    error = "DMA_TASK_MEMORY";
    resetResources();
    const char* restoreError = NULL;
    if (!restoreSd(restoreError)) {
      error = restoreError;
    }
    return false;
  }
  taskHandle = handle;

  WorkerResult result;
  if (xQueueReceive(results, &result, pdMS_TO_TICKS(5000)) != pdTRUE) {
    const char* cleanupError;
    bool cleaned = end(cleanupError);
    error = cleaned ? "DMA_INIT_TIMEOUT" : cleanupError;
    return false;
  }

  if (result.type == RESULT_STOPPED) {
    int operationError = result.error;
    rememberTerminal(result);
    const char* cleanupError;
    bool cleaned = end(cleanupError);
    error = cleaned ? errorTag(operationError) : cleanupError;
    return false;
  }
  if (result.type != RESULT_READY || result.error != PIPELINE_OK ||
      result.cleanupError != PIPELINE_OK) {
    failed = true;
    const char* cleanupError;
    bool cleaned = end(cleanupError);
    error = cleaned ? "DMA_PROTOCOL" : cleanupError;
    return false;
  }

  active = true;
  busy = false;
  failed = false;
  error = NULL;
  return true;
}

bool FullScreenDmaTransfer::submit(const uint8_t* frameBuffer,
                                     const char*& error)
{
  if (!active || frameBuffer == NULL) {
    error = "DMA_INACTIVE";
    return false;
  }
  if (failed) {
    error = "DMA_FAILED";
    return false;
  }
  if (busy) {
    error = "DMA_BUSY";
    return false;
  }

  Command command = { COMMAND_FRAME, frameBuffer };
  if (xQueueSend(reinterpret_cast<QueueHandle_t>(commandQueue), &command,
                 pdMS_TO_TICKS(1000)) != pdTRUE) {
    failed = true;
    error = "DMA_QUEUE_TIMEOUT";
    return false;
  }
  busy = true;
  error = NULL;
  return true;
}

bool FullScreenDmaTransfer::submitIndexed(
    const uint8_t* frameBuffer, const uint16_t palette[256],
    const char*& error)
{
  if (!active || frameBuffer == NULL || palette == NULL) {
    error = "DMA_INACTIVE";
    return false;
  }
  if (failed) {
    error = "DMA_FAILED";
    return false;
  }
  if (busy) {
    error = "DMA_BUSY";
    return false;
  }

  memcpy(indexedPalette, palette, sizeof(indexedPalette));
  Command command = { COMMAND_INDEXED, frameBuffer };
  if (xQueueSend(reinterpret_cast<QueueHandle_t>(commandQueue), &command,
                 pdMS_TO_TICKS(1000)) != pdTRUE) {
    failed = true;
    error = "DMA_QUEUE_TIMEOUT";
    return false;
  }
  busy = true;
  error = NULL;
  return true;
}

bool FullScreenDmaTransfer::poll(bool& completed, uint32_t& durationUs,
                                   const char*& error)
{
  completed = false;
  durationUs = 0;
  if (!active) {
    error = "DMA_INACTIVE";
    return false;
  }
  if (!busy) {
    error = NULL;
    return true;
  }

  WorkerResult result;
  if (xQueueReceive(reinterpret_cast<QueueHandle_t>(resultQueue), &result, 0) !=
      pdTRUE) {
    error = NULL;
    return true;
  }

  busy = false;
  if (result.type == RESULT_STOPPED) {
    rememberTerminal(result);
    active = false;
    failed = true;
    error = result.cleanupError != PIPELINE_OK
        ? errorTag(result.cleanupError) : "DMA_PROTOCOL";
    return false;
  }
  if (result.type != RESULT_FRAME || result.error != PIPELINE_OK ||
      result.cleanupError != PIPELINE_OK) {
    failed = true;
    error = errorTag(result.error != PIPELINE_OK
        ? result.error : PIPELINE_PROTOCOL);
    return false;
  }

  lastCompletedAt = result.completedAtUs;
  completed = true;
  durationUs = result.durationUs;
  error = NULL;
  return true;
}

bool FullScreenDmaTransfer::wait(uint32_t timeoutMs, uint32_t& durationUs,
                                   const char*& error)
{
  durationUs = 0;
  if (!active || !busy) {
    error = "DMA_INACTIVE";
    return false;
  }

  WorkerResult result;
  if (xQueueReceive(reinterpret_cast<QueueHandle_t>(resultQueue), &result,
                    pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
    failed = true;
    error = errorTag(PIPELINE_TIMEOUT);
    return false;
  }

  busy = false;
  if (result.type == RESULT_STOPPED) {
    rememberTerminal(result);
    active = false;
    failed = true;
    error = result.cleanupError != PIPELINE_OK
        ? errorTag(result.cleanupError) : "DMA_PROTOCOL";
    return false;
  }
  if (result.type != RESULT_FRAME || result.error != PIPELINE_OK ||
      result.cleanupError != PIPELINE_OK) {
    failed = true;
    error = errorTag(result.error != PIPELINE_OK
        ? result.error : PIPELINE_PROTOCOL);
    return false;
  }

  lastCompletedAt = result.completedAtUs;
  durationUs = result.durationUs;
  error = NULL;
  return true;
}

bool FullScreenDmaTransfer::isBusy() const
{
  return busy;
}

bool FullScreenDmaTransfer::isWorkerStopped() const
{
  return taskHandle == NULL;
}

bool FullScreenDmaTransfer::isSafe() const
{
  return taskHandle == NULL && commandQueue == NULL && resultQueue == NULL &&
      !poisoned && !dmaFaultLatched && !sdUnmounted && !sdRestorePending &&
      !orphanSdRestorePending;
}

bool FullScreenDmaTransfer::blocksDisplay() const
{
  return taskHandle != NULL || commandQueue != NULL || resultQueue != NULL ||
      active || poisoned || dmaFaultLatched;
}

bool FullScreenDmaTransfer::canRetryCleanup() const
{
  return !poisoned && !dmaFaultLatched;
}

void FullScreenDmaTransfer::serviceSdRestore(uint32_t now)
{
  if (!sdRestorePending || active || taskHandle != NULL ||
      static_cast<int32_t>(now - sdRestoreRetryAtMs) < 0) {
    return;
  }
  const char* error = NULL;
  if (!restoreSd(error) && error != NULL) {
    log_e("LCD DMA SD restore retry: %s", error);
  }
}

uint32_t FullScreenDmaTransfer::lastCompletionAtUs() const
{
  return lastCompletedAt;
}

bool FullScreenDmaTransfer::end(const char*& error, bool* completed,
                                  uint32_t* durationUs)
{
  error = NULL;
  if (completed != NULL) {
    *completed = false;
  }
  if (durationUs != NULL) {
    *durationUs = 0;
  }
  if (taskHandle == NULL) {
    active = false;
    busy = false;
    failed = false;
    resetResources();
    if (poisoned || dmaFaultLatched) {
      error = "DMA_SPI_STATE";
      return false;
    }
    const char* sdError = NULL;
    if (!restoreSd(sdError)) {
      error = sdError != NULL ? sdError : "DMA_SPI_RESTORE";
      return false;
    }
    error = NULL;
    return true;
  }

  if (!terminalReceived) {
    if (commandQueue == NULL || resultQueue == NULL) {
      failed = true;
      error = errorTag(PIPELINE_PROTOCOL);
      return false;
    }

    WorkerResult result;
    while (xQueueReceive(reinterpret_cast<QueueHandle_t>(resultQueue), &result,
                         0) == pdTRUE) {
      if (result.type == RESULT_STOPPED) {
        rememberTerminal(result);
        break;
      }
      if (result.type == RESULT_FRAME || result.type == RESULT_ERROR) {
        busy = false;
        if (result.type == RESULT_FRAME && result.error == PIPELINE_OK &&
            result.cleanupError == PIPELINE_OK) {
          lastCompletedAt = result.completedAtUs;
          if (completed != NULL) {
            *completed = true;
          }
          if (durationUs != NULL) {
            *durationUs = result.durationUs;
          }
        } else if (result.type == RESULT_ERROR ||
                   result.error != PIPELINE_OK) {
          failed = true;
        }
      }
    }

    if (!terminalReceived && !stopSent) {
      Command command = { COMMAND_STOP, NULL };
      if (xQueueSend(reinterpret_cast<QueueHandle_t>(commandQueue), &command,
                     pdMS_TO_TICKS(1000)) != pdTRUE) {
        failed = true;
        error = errorTag(PIPELINE_STOP_QUEUE);
        return false;
      }
      stopSent = true;
    }

    TickType_t started = xTaskGetTickCount();
    while (!terminalReceived &&
           xTaskGetTickCount() - started < pdMS_TO_TICKS(5000)) {
      if (xQueueReceive(reinterpret_cast<QueueHandle_t>(resultQueue), &result,
                        pdMS_TO_TICKS(100)) != pdTRUE) {
        continue;
      }
      if (result.type == RESULT_STOPPED) {
        rememberTerminal(result);
      } else if (result.type == RESULT_FRAME || result.type == RESULT_ERROR) {
        busy = false;
        if (result.type == RESULT_FRAME && result.error == PIPELINE_OK &&
            result.cleanupError == PIPELINE_OK) {
          lastCompletedAt = result.completedAtUs;
          if (completed != NULL) {
            *completed = true;
          }
          if (durationUs != NULL) {
            *durationUs = result.durationUs;
          }
        } else if (result.type == RESULT_ERROR ||
                   result.error != PIPELINE_OK) {
          failed = true;
        }
      }
    }
    if (!terminalReceived) {
      failed = true;
      poisoned = true;
      dmaFaultLatched = true;
      error = errorTag(PIPELINE_STOP_TIMEOUT);
      return false;
    }
  }

  int cleanupError = terminalCleanupError;
  TaskHandle_t handle = reinterpret_cast<TaskHandle_t>(taskHandle);
  taskHandle = NULL;
  vTaskDelete(handle);
  active = false;
  busy = false;
  failed = false;
  resetResources();

  if (cleanupError != PIPELINE_OK) {
    poisoned = true;
    dmaFaultLatched = true;
    error = errorTag(cleanupError);
    return false;
  }
  const char* sdError = NULL;
  if (!restoreSd(sdError)) {
    error = sdError != NULL ? sdError : "DMA_SPI_RESTORE";
    return false;
  }
  error = NULL;
  return true;
}

void FullScreenDmaTransfer::taskEntry(void* argument)
{
  static_cast<FullScreenDmaTransfer*>(argument)->worker();
}

void FullScreenDmaTransfer::worker()
{
  QueueHandle_t commands = reinterpret_cast<QueueHandle_t>(commandQueue);
  QueueHandle_t results = reinterpret_cast<QueueHandle_t>(resultQueue);
  spi_device_handle_t device = NULL;
  uint8_t* dmaBuffers[2] = { NULL, NULL };
  int failure = PIPELINE_OK;
  bool busInitialized = false;
  bool restorationAllowed = true;

  SPI.end();
  if (SPI.bus() != NULL) {
    failure = PIPELINE_SPI_RESTORE;
    restorationAllowed = false;
  }

  spi_bus_config_t busConfig;
  memset(&busConfig, 0, sizeof(busConfig));
  busConfig.mosi_io_num = TFT_MOSI;
  busConfig.miso_io_num = -1;
  busConfig.sclk_io_num = TFT_SCLK;
  busConfig.quadwp_io_num = -1;
  busConfig.quadhd_io_num = -1;
  busConfig.max_transfer_sz = DMA_CHUNK_BYTES;

  esp_err_t status = ESP_OK;
  if (failure == PIPELINE_OK) {
    status = spi_bus_initialize(VSPI_HOST, &busConfig, DMA_CHANNEL);
    if (status != ESP_OK) {
      failure = PIPELINE_BUS_INIT;
      if (status == ESP_ERR_INVALID_STATE) {
        restorationAllowed = false;
      }
    } else {
      busInitialized = true;
    }
  }

  if (failure == PIPELINE_OK) {
    spi_device_interface_config_t deviceConfig;
    memset(&deviceConfig, 0, sizeof(deviceConfig));
    deviceConfig.mode = TFT_SPI_MODE;
    deviceConfig.clock_speed_hz = spiClockHz;
    deviceConfig.spics_io_num = TFT_CS;
    deviceConfig.flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY;
    deviceConfig.queue_size = 2;
    deviceConfig.pre_cb = lcdDcCallback;
    status = spi_bus_add_device(VSPI_HOST, &deviceConfig, &device);
    if (status != ESP_OK) {
      failure = PIPELINE_DEVICE_INIT;
    }
  }

  if (failure == PIPELINE_OK) {
    for (int index = 0; index < 2; ++index) {
      if (sharedDmaBuffers[index] == NULL) {
        sharedDmaBuffers[index] = static_cast<uint8_t*>(heap_caps_malloc(
            DMA_CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
      }
      dmaBuffers[index] = sharedDmaBuffers[index];
      if (dmaBuffers[index] == NULL) {
        failure = PIPELINE_NO_DMA_MEMORY;
        break;
      }
    }
  }

  if (failure != PIPELINE_OK) {
    int cleanupError = cleanupDisplayBus(
        device, busInitialized, restorationAllowed);
    WorkerResult stopped = {
      RESULT_STOPPED, failure, cleanupError, 0, 0
    };
    xQueueSend(results, &stopped, portMAX_DELAY);
    for (;;) {
      vTaskSuspend(NULL);
    }
  }

  WorkerResult ready = {
    RESULT_READY, PIPELINE_OK, PIPELINE_OK, 0, 0
  };
  xQueueSend(results, &ready, portMAX_DELAY);

  for (;;) {
    Command command;
    if (xQueueReceive(commands, &command, portMAX_DELAY) != pdTRUE) {
      continue;
    }
    if (command.type == COMMAND_STOP) {
      break;
    }

    int transferError = PIPELINE_OK;
    uint32_t started = micros();
    if (command.frameBuffer == NULL ||
        (command.type != COMMAND_FRAME && command.type != COMMAND_INDEXED)) {
      transferError = PIPELINE_PROTOCOL;
    } else {
      status = setFullScreenWindow(device, frameWidth, frameHeight);
      if (status == ESP_OK) {
        const uint16_t* palette = command.type == COMMAND_INDEXED
            ? indexedPalette : NULL;
        status = transmitPixels(
            device, command.frameBuffer, frameBytes, palette, dmaBuffers);
      }
      if (status != ESP_OK) {
        transferError = PIPELINE_TRANSFER;
      }
    }
    uint32_t completedAt = micros();
    WorkerResult frame = {
      transferError == PIPELINE_OK ? RESULT_FRAME : RESULT_ERROR,
      transferError,
      PIPELINE_OK,
      static_cast<uint32_t>(completedAt - started),
      completedAt
    };
    xQueueSend(results, &frame, portMAX_DELAY);
  }

  int cleanupError = cleanupDisplayBus(
      device, busInitialized, restorationAllowed);
  WorkerResult stopped = {
    RESULT_STOPPED, PIPELINE_OK, cleanupError, 0, 0
  };
  xQueueSend(results, &stopped, portMAX_DELAY);
  for (;;) {
    vTaskSuspend(NULL);
  }
}

void FullScreenDmaTransfer::rememberTerminal(const WorkerResult& result)
{
  terminalReceived = true;
  terminalError = result.error;
  terminalCleanupError = result.cleanupError;
}

void FullScreenDmaTransfer::resetResources()
{
  if (commandQueue != NULL) {
    vQueueDelete(reinterpret_cast<QueueHandle_t>(commandQueue));
    commandQueue = NULL;
  }
  if (resultQueue != NULL) {
    vQueueDelete(reinterpret_cast<QueueHandle_t>(resultQueue));
    resultQueue = NULL;
  }
  taskHandle = NULL;
  terminalReceived = false;
  stopSent = false;
  terminalError = PIPELINE_OK;
  terminalCleanupError = PIPELINE_OK;
}

bool FullScreenDmaTransfer::restoreSd(const char*& error)
{
  if (!sdUnmounted && !sdRestorePending) {
    sdWasMounted = false;
    error = NULL;
    return true;
  }
  if (sdRestorePending &&
      static_cast<int32_t>(millis() - sdRestoreRetryAtMs) < 0) {
    error = "SD_RESTORE";
    return false;
  }
  if (SPI.bus() == NULL) {
    error = "DMA_SPI_RESTORE";
    return false;
  }
  if ((sdWasMounted || sdRestorePending) &&
      !SD.begin(SD_CARD_CS_PIN, SPI, SD_CARD_FREQUENCY)) {
    sdWasMounted = false;
    sdUnmounted = false;
    sdRestorePending = true;
    sdRestoreRetryAtMs = millis() + 1000;
    orphanSdRestorePending = true;
    orphanSdRestoreRetryAtMs = sdRestoreRetryAtMs;
    error = "SD_RESTORE";
    return false;
  }
  sdWasMounted = false;
  sdUnmounted = false;
  sdRestorePending = false;
  sdRestoreRetryAtMs = 0;
  orphanSdRestorePending = false;
  orphanSdRestoreRetryAtMs = 0;
  error = NULL;
  return true;
}

void fullScreenDmaServicePendingSdRestore(uint32_t now)
{
  if (!orphanSdRestorePending ||
      static_cast<int32_t>(now - orphanSdRestoreRetryAtMs) < 0) {
    return;
  }
  if (SPI.bus() == NULL) {
    orphanSdRestoreRetryAtMs = now + 1000;
    return;
  }
  if (SD.begin(SD_CARD_CS_PIN, SPI, SD_CARD_FREQUENCY)) {
    orphanSdRestorePending = false;
    orphanSdRestoreRetryAtMs = 0;
    return;
  }
  orphanSdRestoreRetryAtMs = now + 30000;
  log_e("LCD DMA SD restore retry: SD_RESTORE");
}

const char* FullScreenDmaTransfer::errorTag(int error) const
{
  switch (error) {
    case PIPELINE_NO_DMA_MEMORY:
      return "DMA_MEMORY";
    case PIPELINE_BUS_INIT:
      return "DMA_BUS_INIT";
    case PIPELINE_BUS_OWNED:
      return "DMA_BUS_OWNED";
    case PIPELINE_DEVICE_INIT:
      return "DMA_DEVICE_INIT";
    case PIPELINE_TIMEOUT:
      return "DMA_TIMEOUT";
    case PIPELINE_PROTOCOL:
      return "DMA_PROTOCOL";
    case PIPELINE_DEVICE_REMOVE:
      return "DMA_DEVICE_REMOVE";
    case PIPELINE_BUS_FREE:
      return "DMA_BUS_FREE";
    case PIPELINE_SPI_RESTORE:
      return "DMA_SPI_RESTORE";
    case PIPELINE_STOP_QUEUE:
      return "DMA_STOP_QUEUE";
    case PIPELINE_STOP_TIMEOUT:
      return "DMA_STOP_TIMEOUT";
    case PIPELINE_TRANSFER:
    default:
      return "DMA_TRANSFER";
  }
}
