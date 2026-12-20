#include <Arduino.h>

#include "src/engine/RawWadVfs.h"
#include "src/engine/WiphoneDoomProfile.h"

extern "C" void WiPhoneDoomRun(void);

namespace {

constexpr size_t TASK_STACK_BYTES = 64 * 1024;
static_assert(TASK_STACK_BYTES == 65536, "benchmark task stack must be 64 KiB");
static_assert(sizeof(StackType_t) == 1, "FreeRTOS stack depth must use bytes");
TaskHandle_t taskHandle = NULL;

void benchmarkTask(void*) {
    WiPhoneDoomRun();
}

void failBoot(const char* error) {
    printf("FPDOOM_BOOT,V1,status=FAIL,error=%s\n", error ? error : "UNKNOWN");
    fflush(stdout);
}

}  // namespace

void setup() {
    Serial.begin(500000);
    setvbuf(stdout, NULL, _IONBF, 0);
    delay(50);

    if (getCpuFrequencyMhz() != 240) {
        failBoot("CPU_FREQUENCY");
        return;
    }

    WiPhoneDoom::RawWadVfs::Config config = {
        WIPHONE_DOOM_APP_PARTITION_ADDRESS,
        WIPHONE_DOOM_APP_PARTITION_SIZE,
        WIPHONE_DOOM_WAD_ADDRESS,
        WIPHONE_DOOM_WAD_SIZE,
        {0}
    };
    memcpy(config.wadSha256, WIPHONE_DOOM_WAD_SHA256, sizeof(config.wadSha256));

    const char* error = NULL;
    if (!WiPhoneDoom::RawWadVfs::mount(config, error)) {
        failBoot(error);
        return;
    }

    if (xTaskCreatePinnedToCore(
            benchmarkTask,
            "fpdoom",
            TASK_STACK_BYTES,
            NULL,
            2,
            &taskHandle,
            1) != pdPASS) {
        taskHandle = NULL;
        failBoot("TASK_CREATE");
    }
}

void loop() {
    delay(1000);
}
