#include <Arduino.h>

#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "src/engine/RawWadVfs.h"
#include "src/engine/WiphonePrBoomProfile.h"

#if !CONFIG_SPIRAM_USE_CAPS_ALLOC
#error "Arduino-ESP32 must expose PSRAM through heap capabilities"
#endif

extern "C" void WiPhonePrBoomRun(void);
extern "C" void WiPhonePrBoomFinalize(const char* cleanupError);

namespace {

constexpr uint32_t PRBOOM_TASK_STACK_BYTES = WIPHONE_PRBOOM_TASK_STACK_BYTES;
static_assert(PRBOOM_TASK_STACK_BYTES == 64u * 1024u,
              "PRBOOM benchmark task stack must be exactly 64 KiB");
static_assert(sizeof(StackType_t) == 1,
              "Arduino-ESP32 1.0.5 FreeRTOS stack depth must be byte based");
static_assert((portStackMemoryCaps & MALLOC_CAP_INTERNAL) != 0 &&
                  (portStackMemoryCaps & MALLOC_CAP_SPIRAM) == 0,
              "PrBoom task stack must remain in internal RAM");
TaskHandle_t prboomTaskHandle = NULL;

void stopCurrentTask() {
    for (;;)
        vTaskDelay(portMAX_DELAY);
}

void benchmarkTask(void*) {
    WiPhonePrBoomRun();
    const char* cleanupError = NULL;
    if (!WiPhonePrBoom::RawWadVfs::unmount(cleanupError)) {
        if (cleanupError == NULL)
            cleanupError = "VFS_UNMOUNT";
    }
    WiPhonePrBoomFinalize(cleanupError);
    stopCurrentTask();
}

void failBoot(const char* error) {
    printf("PRBOOM_BOOT,V1,status=FAIL,error=%s\n",
           error != NULL ? error : "UNKNOWN");
    fflush(stdout);
}

}  // namespace

void setup() {
    Serial.begin(WIPHONE_PRBOOM_UART_BAUD);
    setvbuf(stdout, NULL, _IONBF, 0);
    delay(50);

    if (getCpuFrequencyMhz() != WIPHONE_PRBOOM_CPU_FREQUENCY_MHZ) {
        failBoot("CPU_FREQUENCY");
        return;
    }
    if (!psramFound() || ESP.getPsramSize() == 0 ||
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == 0 ||
        !heap_caps_check_integrity_all(false)) {
        failBoot("PSRAM_PREFLIGHT");
        return;
    }

    WiPhonePrBoom::RawWadVfs::Config config = {
        WIPHONE_PRBOOM_APP_PARTITION_ADDRESS,
        WIPHONE_PRBOOM_APP_PARTITION_SIZE,
        WIPHONE_PRBOOM_WAD_ADDRESS,
        WIPHONE_PRBOOM_WAD_SIZE,
        {0}
    };
    memcpy(config.wadSha256, WIPHONE_PRBOOM_WAD_SHA256,
           sizeof(config.wadSha256));

    const char* error = NULL;
    if (!WiPhonePrBoom::RawWadVfs::mount(config, error)) {
        failBoot(error);
        return;
    }

    if (xTaskCreatePinnedToCore(
            benchmarkTask,
            "prboom",
            PRBOOM_TASK_STACK_BYTES,
            NULL,
            WIPHONE_PRBOOM_TASK_PRIORITY,
            &prboomTaskHandle,
            WIPHONE_PRBOOM_TASK_CORE) != pdPASS) {
        prboomTaskHandle = NULL;
        const char* cleanupError = NULL;
        WiPhonePrBoom::RawWadVfs::unmount(cleanupError);
        failBoot("TASK_CREATE");
    }
}

void loop() {
    delay(1000);
}
