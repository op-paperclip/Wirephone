#include "WiPhonePrBoomHardware.h"

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "soc/soc_memory_layout.h"

namespace {

const uint8_t SX1509_ADDRESS = 0x3E;
const uint8_t SN7326_ADDRESS = 0x58;
const int I2C_SDA_PIN = 15;
const int I2C_SCL_PIN = 25;
const int KEYPAD_INTERRUPT_PIN = 35;

const int TFT_MOSI_PIN = 23;
const int TFT_SCLK_PIN = 18;
const int TFT_CS_PIN = 5;
const int TFT_DC_PIN = 26;
const uint32_t TFT_INIT_CLOCK_HZ = 26666667u;
const uint32_t TFT_DMA_CLOCK_HZ = 80000000u;

const size_t DOOM_WIDTH = 320u;
const size_t DOOM_HEIGHT = 240u;
const size_t DOOM_SCREEN_BYTES = DOOM_WIDTH * DOOM_HEIGHT;
const size_t DMA_CHUNK_BYTES = 4088u;
const uint32_t DMA_WORKER_STACK_BYTES = 4096u;
const TickType_t SPI_TIMEOUT = pdMS_TO_TICKS(2000);

const uint8_t SN7326_MORE = 0x80;
const uint8_t SN7326_PRESSED = 0x40;
const uint8_t SN7326_KEYS_MASK = 0x3F;

const uint8_t SX_REG_INPUT_DISABLE_B = 0x00;
const uint8_t SX_REG_PULL_UP_B = 0x06;
const uint8_t SX_REG_DIR_B = 0x0E;
const uint8_t SX_REG_DIR_A = 0x0F;
const uint8_t SX_REG_DATA_B = 0x10;
const uint8_t SX_REG_DATA_A = 0x11;
const uint8_t SX_REG_CLOCK = 0x1E;
const uint8_t SX_REG_MISC = 0x1F;
const uint8_t SX_REG_LED_ENABLE_B = 0x20;
const uint8_t SX_REG_I_ON_9 = 0x4D;
const uint8_t SX_REG_RESET = 0x7D;

const uint8_t ST7789_SLPOUT = 0x11;
const uint8_t ST7789_NORON = 0x13;
const uint8_t ST7789_INVOFF = 0x20;
const uint8_t ST7789_DISPON = 0x29;
const uint8_t ST7789_CASET = 0x2A;
const uint8_t ST7789_RASET = 0x2B;
const uint8_t ST7789_RAMWR = 0x2C;
const uint8_t ST7789_MADCTL = 0x36;
const uint8_t ST7789_COLMOD = 0x3A;

const uint8_t RESULT_READY = 1;
const uint8_t RESULT_FRAME = 2;
const uint8_t RESULT_ERROR = 3;

struct DisplayCommand {
    const uint8_t *frame;
};

struct DisplayResult {
    uint8_t type;
    int error;
    uint32_t conversionUs;
    uint32_t durationUs;
    uint32_t completedAtUs;
    size_t stackFree;
};

QueueHandle_t displayCommands;
QueueHandle_t displayResults;
TaskHandle_t displayTask;
uint8_t *doomScreen;
uint8_t *displayIndexed;
uint32_t displayPaletteLow[256];
uint32_t displayPaletteHigh[256];
bool displayBusy;
const char *displayFailure;
volatile bool keypadPending = true;
uint32_t keypadHeld;
uint32_t keypadLastPollMs;
volatile bool overlayEnabled = true;
uint32_t completedFrames;
uint32_t completedWindowFrames;
uint32_t completedWindowStartUs;
uint32_t visualFpsMilli;
uint32_t gameTpsMilli;
uint32_t lastStageUs;
uint32_t lastConvertUs;
uint32_t lastDisplayUs;
uint32_t telemetryGametic;
uint32_t telemetrySkipped;
uint32_t telemetryWindowGametic;
uint32_t telemetryWindowStartUs;
size_t displayWorkerStackFree;

bool writeI2cRegister(uint8_t address, uint8_t reg, uint8_t value)
{
    Wire.beginTransmission(address);
    if (Wire.write(reg) != 1 || Wire.write(value) != 1)
        return false;
    return Wire.endTransmission() == 0;
}

bool readI2cRegister(uint8_t address, uint8_t reg, uint8_t &value)
{
    Wire.beginTransmission(address);
    if (Wire.write(reg) != 1 || Wire.endTransmission() != 0)
        return false;
    if (Wire.requestFrom(address, static_cast<uint8_t>(1)) != 1)
        return false;
    value = static_cast<uint8_t>(Wire.read());
    return true;
}

bool updateI2cBits(uint8_t address, uint8_t reg, uint8_t setMask,
                   uint8_t clearMask)
{
    uint8_t value;
    if (!readI2cRegister(address, reg, value))
        return false;
    value = static_cast<uint8_t>((value | setMask) & ~clearMask);
    return writeI2cRegister(address, reg, value);
}

bool initializeExtender()
{
    if (!writeI2cRegister(SX1509_ADDRESS, SX_REG_RESET, 0x12) ||
        !writeI2cRegister(SX1509_ADDRESS, SX_REG_RESET, 0x34))
        return false;
    delay(2);

    // Keep power asserted, keep the keypad LED on, and pulse LCD reset.
    if (!updateI2cBits(SX1509_ADDRESS, SX_REG_DIR_A, 0, (1u << 3) | (1u << 5)) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_DATA_A, 1u << 5, 1u << 3) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_DIR_B, 0, 1u << 0) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_DATA_B, 0, 1u << 0))
        return false;
    delay(20);
    if (!updateI2cBits(SX1509_ADDRESS, SX_REG_DATA_B, 1u << 0, 0))
        return false;
    delay(120);

    // Pin 9 drives the inverted LCD backlight through the SX1509 LED engine.
    if (!updateI2cBits(SX1509_ADDRESS, SX_REG_INPUT_DISABLE_B, 1u << 1, 0) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_PULL_UP_B, 0, 1u << 1) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_DIR_B, 0, 1u << 1) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_CLOCK, 1u << 6, 1u << 5) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_MISC, 1u << 4,
                       (1u << 7) | (1u << 3)) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_LED_ENABLE_B, 1u << 1, 0) ||
        !updateI2cBits(SX1509_ADDRESS, SX_REG_DATA_B, 0, 1u << 1) ||
        !writeI2cRegister(SX1509_ADDRESS, SX_REG_I_ON_9, 0xFF))
        return false;
    return true;
}

void writeTftCommand(uint8_t command, const uint8_t *data, size_t length)
{
    SPI.beginTransaction(SPISettings(TFT_INIT_CLOCK_HZ, MSBFIRST, SPI_MODE0));
    digitalWrite(TFT_CS_PIN, LOW);
    digitalWrite(TFT_DC_PIN, LOW);
    SPI.transfer(command);
    if (length != 0) {
        digitalWrite(TFT_DC_PIN, HIGH);
        for (size_t index = 0; index < length; ++index)
            SPI.transfer(data[index]);
    }
    digitalWrite(TFT_CS_PIN, HIGH);
    SPI.endTransaction();
}

bool initializeTft()
{
    static const uint8_t madctlInit[] = {0x00, 0x48};
    static const uint8_t displayFunction[] = {0x0A, 0x82};
    static const uint8_t colorMode[] = {0x55};
    static const uint8_t porch[] = {0x0C, 0x0C, 0x00, 0x33, 0x33};
    static const uint8_t gate[] = {0x35};
    static const uint8_t vcom[] = {0x28};
    static const uint8_t lcm[] = {0x0C};
    static const uint8_t vdvEnable[] = {0x01, 0xFF};
    static const uint8_t vrh[] = {0x10};
    static const uint8_t vdv[] = {0x20};
    static const uint8_t frameRate[] = {0x0F};
    static const uint8_t power[] = {0xA4, 0xA1};
    static const uint8_t positiveGamma[] = {
        0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x32,
        0x44, 0x42, 0x06, 0x0E, 0x12, 0x14, 0x17
    };
    static const uint8_t negativeGamma[] = {
        0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x31,
        0x54, 0x47, 0x0E, 0x1C, 0x17, 0x1B, 0x1E
    };
    static const uint8_t landscapeMadctl[] = {0x68};
    static const uint8_t columns[] = {0x00, 0x00, 0x01, 0x3F};
    static const uint8_t rows[] = {0x00, 0x00, 0x00, 0xEF};

    pinMode(TFT_CS_PIN, OUTPUT);
    pinMode(TFT_DC_PIN, OUTPUT);
    digitalWrite(TFT_CS_PIN, HIGH);
    SPI.begin(TFT_SCLK_PIN, -1, TFT_MOSI_PIN, -1);

    writeTftCommand(ST7789_SLPOUT, NULL, 0);
    delay(120);
    writeTftCommand(ST7789_NORON, NULL, 0);
    writeTftCommand(ST7789_MADCTL, madctlInit, sizeof(madctlInit));
    writeTftCommand(0xB6, displayFunction, sizeof(displayFunction));
    writeTftCommand(ST7789_COLMOD, colorMode, sizeof(colorMode));
    writeTftCommand(0xB2, porch, sizeof(porch));
    writeTftCommand(0xB7, gate, sizeof(gate));
    writeTftCommand(0xBB, vcom, sizeof(vcom));
    writeTftCommand(0xC0, lcm, sizeof(lcm));
    writeTftCommand(0xC2, vdvEnable, sizeof(vdvEnable));
    writeTftCommand(0xC3, vrh, sizeof(vrh));
    writeTftCommand(0xC4, vdv, sizeof(vdv));
    writeTftCommand(0xC6, frameRate, sizeof(frameRate));
    writeTftCommand(0xD0, power, sizeof(power));
    writeTftCommand(0xE0, positiveGamma, sizeof(positiveGamma));
    writeTftCommand(0xE1, negativeGamma, sizeof(negativeGamma));
    writeTftCommand(ST7789_INVOFF, NULL, 0);
    writeTftCommand(ST7789_MADCTL, landscapeMadctl, sizeof(landscapeMadctl));
    writeTftCommand(ST7789_CASET, columns, sizeof(columns));
    writeTftCommand(ST7789_RASET, rows, sizeof(rows));
    delay(120);
    writeTftCommand(ST7789_DISPON, NULL, 0);
    SPI.end();
    return SPI.bus() == NULL;
}

void lcdDcCallback(spi_transaction_t *transaction)
{
    gpio_set_level(static_cast<gpio_num_t>(TFT_DC_PIN),
                   transaction->user != NULL ? 1 : 0);
}

esp_err_t transmitInline(spi_device_handle_t device, bool data,
                         const uint8_t *bytes, size_t length)
{
    spi_transaction_t transaction;
    memset(&transaction, 0, sizeof(transaction));
    transaction.flags = SPI_TRANS_USE_TXDATA;
    transaction.length = length * 8u;
    transaction.user = data ? reinterpret_cast<void *>(1) : NULL;
    memcpy(transaction.tx_data, bytes, length);
    esp_err_t status = spi_device_queue_trans(device, &transaction, SPI_TIMEOUT);
    if (status != ESP_OK)
        return status;
    spi_transaction_t *completed = NULL;
    status = spi_device_get_trans_result(device, &completed, SPI_TIMEOUT);
    return status == ESP_OK && completed == &transaction ? ESP_OK : ESP_FAIL;
}

esp_err_t setLandscapeWindow(spi_device_handle_t device)
{
    static const uint8_t columns[] = {0x00, 0x00, 0x01, 0x3F};
    static const uint8_t rows[] = {0x00, 0x00, 0x00, 0xEF};
    esp_err_t status = transmitInline(device, false, &ST7789_CASET, 1);
    if (status == ESP_OK)
        status = transmitInline(device, true, columns, sizeof(columns));
    if (status == ESP_OK)
        status = transmitInline(device, false, &ST7789_RASET, 1);
    if (status == ESP_OK)
        status = transmitInline(device, true, rows, sizeof(rows));
    if (status == ESP_OK)
        status = transmitInline(device, false, &ST7789_RAMWR, 1);
    return status;
}

void drawOverlayChunk(uint16_t *pixels, size_t firstPixel, size_t pixelCount);

void convertPixels(const uint8_t *source, uint8_t *destination,
                   size_t firstPixel, size_t pixelCount)
{
    uint32_t *target = reinterpret_cast<uint32_t *>(destination);
    for (size_t offset = 0; offset < pixelCount; offset += 2u) {
        *target++ = displayPaletteLow[source[offset]] |
                    displayPaletteHigh[source[offset + 1u]];
    }
    drawOverlayChunk(reinterpret_cast<uint16_t *>(destination), firstPixel,
                     pixelCount);
}

esp_err_t transmitPixels(spi_device_handle_t device, const uint8_t *source,
                         uint8_t *dmaBuffers[2], uint32_t &conversionUs)
{
    spi_transaction_t transactions[2];
    memset(transactions, 0, sizeof(transactions));
    size_t offset = 0;
    int queued = 0;
    conversionUs = 0;

    for (int slot = 0; slot < 2 && offset < DOOM_SCREEN_BYTES; ++slot) {
        size_t pixels = DOOM_SCREEN_BYTES - offset;
        if (pixels > DMA_CHUNK_BYTES / sizeof(uint16_t))
            pixels = DMA_CHUNK_BYTES / sizeof(uint16_t);
        uint32_t conversionStarted = micros();
        convertPixels(source + offset, dmaBuffers[slot], offset, pixels);
        conversionUs += static_cast<uint32_t>(micros() - conversionStarted);
        transactions[slot].length = pixels * sizeof(uint16_t) * 8u;
        transactions[slot].tx_buffer = dmaBuffers[slot];
        transactions[slot].user = reinterpret_cast<void *>(1);
        esp_err_t status = spi_device_queue_trans(device, &transactions[slot],
                                                  SPI_TIMEOUT);
        if (status != ESP_OK)
            return status;
        offset += pixels;
        ++queued;
    }

    while (queued != 0) {
        spi_transaction_t *completed = NULL;
        esp_err_t status = spi_device_get_trans_result(device, &completed,
                                                       SPI_TIMEOUT);
        if (status != ESP_OK)
            return status;
        int slot;
        if (completed == &transactions[0])
            slot = 0;
        else if (completed == &transactions[1])
            slot = 1;
        else
            return ESP_FAIL;
        --queued;
        if (offset >= DOOM_SCREEN_BYTES)
            continue;

        size_t pixels = DOOM_SCREEN_BYTES - offset;
        if (pixels > DMA_CHUNK_BYTES / sizeof(uint16_t))
            pixels = DMA_CHUNK_BYTES / sizeof(uint16_t);
        uint32_t conversionStarted = micros();
        convertPixels(source + offset, dmaBuffers[slot], offset, pixels);
        conversionUs += static_cast<uint32_t>(micros() - conversionStarted);
        memset(&transactions[slot], 0, sizeof(transactions[slot]));
        transactions[slot].length = pixels * sizeof(uint16_t) * 8u;
        transactions[slot].tx_buffer = dmaBuffers[slot];
        transactions[slot].user = reinterpret_cast<void *>(1);
        status = spi_device_queue_trans(device, &transactions[slot], SPI_TIMEOUT);
        if (status != ESP_OK)
            return status;
        offset += pixels;
        ++queued;
    }
    return ESP_OK;
}

void displayWorker(void *)
{
    spi_device_handle_t device = NULL;
    uint8_t *dmaBuffers[2] = {NULL, NULL};
    int error = 0;

    spi_bus_config_t busConfig;
    memset(&busConfig, 0, sizeof(busConfig));
    busConfig.mosi_io_num = TFT_MOSI_PIN;
    busConfig.miso_io_num = -1;
    busConfig.sclk_io_num = TFT_SCLK_PIN;
    busConfig.quadwp_io_num = -1;
    busConfig.quadhd_io_num = -1;
    busConfig.max_transfer_sz = DMA_CHUNK_BYTES;
    if (spi_bus_initialize(VSPI_HOST, &busConfig, 1) != ESP_OK)
        error = 1;

    if (error == 0) {
        spi_device_interface_config_t deviceConfig;
        memset(&deviceConfig, 0, sizeof(deviceConfig));
        deviceConfig.mode = 0;
        deviceConfig.clock_speed_hz = TFT_DMA_CLOCK_HZ;
        deviceConfig.spics_io_num = TFT_CS_PIN;
        deviceConfig.flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY;
        deviceConfig.queue_size = 2;
        deviceConfig.pre_cb = lcdDcCallback;
        if (spi_bus_add_device(VSPI_HOST, &deviceConfig, &device) != ESP_OK)
            error = 2;
    }

    for (int index = 0; error == 0 && index < 2; ++index) {
        dmaBuffers[index] = static_cast<uint8_t *>(heap_caps_malloc(
            DMA_CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (dmaBuffers[index] == NULL)
            error = 3;
    }

    DisplayResult ready = {
        static_cast<uint8_t>(error == 0 ? RESULT_READY : RESULT_ERROR),
        error, 0, 0, 0,
        static_cast<size_t>(uxTaskGetStackHighWaterMark(NULL)) * sizeof(StackType_t)
    };
    xQueueSend(displayResults, &ready, portMAX_DELAY);
    if (error != 0) {
        for (;;)
            vTaskSuspend(NULL);
    }

    for (;;) {
        DisplayCommand command;
        if (xQueueReceive(displayCommands, &command, portMAX_DELAY) != pdTRUE)
            continue;
        uint32_t started = micros();
        uint32_t conversionUs = 0;
        esp_err_t status = command.frame == NULL
            ? ESP_ERR_INVALID_ARG : setLandscapeWindow(device);
        if (status == ESP_OK)
            status = transmitPixels(device, command.frame, dmaBuffers,
                                    conversionUs);
        uint32_t completedAt = micros();
        DisplayResult result = {
            static_cast<uint8_t>(status == ESP_OK ? RESULT_FRAME : RESULT_ERROR),
            status == ESP_OK ? 0 : 4, conversionUs,
            static_cast<uint32_t>(completedAt - started), completedAt,
            static_cast<size_t>(uxTaskGetStackHighWaterMark(NULL)) * sizeof(StackType_t)
        };
        xQueueSend(displayResults, &result, portMAX_DELAY);
    }
}

uint16_t glyph(char character)
{
    switch (character) {
        case '0': return 0x7B6F;
        case '1': return 0x2492;
        case '2': return 0x73E7;
        case '3': return 0x73CF;
        case '4': return 0x5BC9;
        case '5': return 0x79CF;
        case '6': return 0x79EF;
        case '7': return 0x7249;
        case '8': return 0x7BEF;
        case '9': return 0x7BCF;
        case 'F': return 0x79E4;
        case 'P': return 0x7BE4;
        case 'S': return 0x79CF;
        case 'T': return 0x7249;
        case '.': return 0x0002;
        case ' ': return 0;
        default: return 0;
    }
}

void drawOverlayChunk(uint16_t *pixels, size_t firstPixel, size_t pixelCount)
{
    const size_t overlayPixels = 7u * DOOM_WIDTH;
    if (!overlayEnabled || firstPixel >= overlayPixels)
        return;

    size_t clearCount = overlayPixels - firstPixel;
    if (clearCount > pixelCount)
        clearCount = pixelCount;
    memset(pixels, 0, clearCount * sizeof(uint16_t));
    if (firstPixel >= 6u * DOOM_WIDTH)
        return;

    char text[40];
    snprintf(text, sizeof(text), "FPS %u.%u T %u.%u",
             visualFpsMilli / 1000u, (visualFpsMilli / 100u) % 10u,
             gameTpsMilli / 1000u, (gameTpsMilli / 100u) % 10u);
    int xOrigin = 2;
    const size_t endPixel = firstPixel + pixelCount;
    for (const char *cursor = text; *cursor != '\0'; ++cursor, xOrigin += 4) {
        uint16_t bits = glyph(*cursor);
        for (int y = 0; y < 5; ++y)
            for (int x = 0; x < 3; ++x) {
                if ((bits & (UINT16_C(1) << (14 - (y * 3 + x)))) == 0)
                    continue;
                size_t pixel = static_cast<size_t>(y + 1) * DOOM_WIDTH +
                               static_cast<size_t>(xOrigin + x);
                if (pixel >= firstPixel && pixel < endPixel)
                    pixels[pixel - firstPixel] = 0xFFFF;
            }
    }
}

void updateCompletedStats(uint32_t completedAtUs)
{
    ++completedFrames;
    ++completedWindowFrames;
    if (completedWindowStartUs == 0)
        completedWindowStartUs = completedAtUs;
    uint32_t elapsed = completedAtUs - completedWindowStartUs;
    if (elapsed >= 1000000u) {
        visualFpsMilli = static_cast<uint32_t>(
            static_cast<uint64_t>(completedWindowFrames) * UINT64_C(1000000000) /
            elapsed);
        completedWindowFrames = 0;
        completedWindowStartUs = completedAtUs;
    }
}

int keyIndexFromRaw(uint8_t raw)
{
    switch (raw & SN7326_KEYS_MASK) {
        case 0x21: return WIPHONE_PRBOOM_KEY_0;
        case 0x08: return WIPHONE_PRBOOM_KEY_1;
        case 0x09: return WIPHONE_PRBOOM_KEY_2;
        case 0x0A: return WIPHONE_PRBOOM_KEY_3;
        case 0x10: return WIPHONE_PRBOOM_KEY_4;
        case 0x11: return WIPHONE_PRBOOM_KEY_5;
        case 0x12: return WIPHONE_PRBOOM_KEY_6;
        case 0x18: return WIPHONE_PRBOOM_KEY_7;
        case 0x19: return WIPHONE_PRBOOM_KEY_8;
        case 0x1A: return WIPHONE_PRBOOM_KEY_9;
        case 0x20: return WIPHONE_PRBOOM_KEY_ASTERISK;
        case 0x22: return WIPHONE_PRBOOM_KEY_HASH;
        case 0x02: return WIPHONE_PRBOOM_KEY_UP;
        case 0x01: return WIPHONE_PRBOOM_KEY_DOWN;
        case 0x0C: return WIPHONE_PRBOOM_KEY_LEFT;
        case 0x1C: return WIPHONE_PRBOOM_KEY_RIGHT;
        case 0x14: return WIPHONE_PRBOOM_KEY_OK;
        case 0x24: return WIPHONE_PRBOOM_KEY_BACK;
        case 0x04: return WIPHONE_PRBOOM_KEY_SELECT;
        case 0x00: return WIPHONE_PRBOOM_KEY_CALL;
        case 0x03: return WIPHONE_PRBOOM_KEY_END;
        case 0x0B: return WIPHONE_PRBOOM_KEY_F1;
        case 0x13: return WIPHONE_PRBOOM_KEY_F2;
        case 0x1B: return WIPHONE_PRBOOM_KEY_F3;
        case 0x23: return WIPHONE_PRBOOM_KEY_F4;
        default: return -1;
    }
}

void IRAM_ATTR keypadInterrupt()
{
    keypadPending = true;
}

bool queueLcdFrame(const uint8_t *frame)
{
    DisplayCommand command = {frame};
    if (xQueueSend(displayCommands, &command, pdMS_TO_TICKS(100)) != pdTRUE)
        return false;
    displayBusy = true;
    return true;
}

}  // namespace

extern "C" bool WiPhonePrBoomHardwareBegin(const char **error)
{
    static_assert(sizeof(StackType_t) == 1,
                  "Arduino-ESP32 1.0.5 task stacks must be byte based");
    *error = NULL;
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
    Wire.setClock(400000);
    if (!initializeExtender()) {
        *error = "GPIO_EXTENDER";
        return false;
    }
    if (!writeI2cRegister(SN7326_ADDRESS, 0x08, 0x56)) {
        *error = "KEYPAD_CONFIG";
        return false;
    }
    pinMode(KEYPAD_INTERRUPT_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(KEYPAD_INTERRUPT_PIN), keypadInterrupt,
                    FALLING);

    doomScreen = static_cast<uint8_t *>(heap_caps_malloc(
        DOOM_SCREEN_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    displayIndexed = static_cast<uint8_t *>(heap_caps_malloc(
        DOOM_SCREEN_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (doomScreen == NULL || displayIndexed == NULL ||
        esp_ptr_external_ram(doomScreen) ||
        !esp_ptr_external_ram(displayIndexed)) {
        *error = "FRAMEBUFFER_MEMORY";
        return false;
    }
    memset(doomScreen, 0, DOOM_SCREEN_BYTES);
    memset(displayIndexed, 0, DOOM_SCREEN_BYTES);
    memset(displayPaletteLow, 0, sizeof(displayPaletteLow));
    memset(displayPaletteHigh, 0, sizeof(displayPaletteHigh));

    if (!initializeTft()) {
        *error = "TFT_INIT";
        return false;
    }

    displayCommands = xQueueCreate(1, sizeof(DisplayCommand));
    displayResults = xQueueCreate(2, sizeof(DisplayResult));
    if (displayCommands == NULL || displayResults == NULL) {
        *error = "DISPLAY_QUEUE_MEMORY";
        return false;
    }
    if (xTaskCreatePinnedToCore(displayWorker, "doom-lcd", DMA_WORKER_STACK_BYTES,
                                NULL, 3, &displayTask, 0) != pdPASS) {
        *error = "DISPLAY_TASK_MEMORY";
        return false;
    }
    DisplayResult ready;
    if (xQueueReceive(displayResults, &ready, pdMS_TO_TICKS(5000)) != pdTRUE ||
        ready.type != RESULT_READY || ready.error != 0) {
        *error = "DISPLAY_WORKER_INIT";
        return false;
    }
    displayWorkerStackFree = ready.stackFree;
    if (!queueLcdFrame(displayIndexed)) {
        *error = "DISPLAY_INITIAL_FRAME";
        return false;
    }
    return true;
}

extern "C" uint8_t *WiPhonePrBoomDoomScreen(void)
{
    return doomScreen;
}

extern "C" bool WiPhonePrBoomDisplayReady(const char **error)
{
    *error = NULL;
    if (displayFailure != NULL) {
        *error = displayFailure;
        return false;
    }
    if (!displayBusy)
        return true;

    DisplayResult result;
    if (xQueueReceive(displayResults, &result, 0) != pdTRUE)
        return false;
    displayBusy = false;
    displayWorkerStackFree = result.stackFree;
    lastConvertUs = result.conversionUs;
    lastDisplayUs = result.durationUs;
    if (result.type != RESULT_FRAME || result.error != 0) {
        displayFailure = "DISPLAY_TRANSFER";
        *error = displayFailure;
        return false;
    }
    updateCompletedStats(result.completedAtUs);
    return true;
}

extern "C" bool WiPhonePrBoomPresent(const uint8_t *indexed, int pitch,
                                      const uint16_t palette[256],
                                      const char **error)
{
    *error = NULL;
    if (displayBusy || indexed == NULL || palette == NULL || pitch != 320) {
        *error = "DISPLAY_PRESENT_STATE";
        return false;
    }
    uint32_t stagingStarted = micros();
    memcpy(displayIndexed, indexed, DOOM_SCREEN_BYTES);
    for (size_t index = 0; index < 256u; ++index) {
        displayPaletteLow[index] = palette[index];
        displayPaletteHigh[index] = static_cast<uint32_t>(palette[index]) << 16;
    }
    lastStageUs = static_cast<uint32_t>(micros() - stagingStarted);
    if (!queueLcdFrame(displayIndexed)) {
        *error = "DISPLAY_QUEUE";
        return false;
    }
    return true;
}

extern "C" uint32_t WiPhonePrBoomReadKeys(void)
{
    uint32_t now = millis();
    if (!keypadPending && static_cast<uint32_t>(now - keypadLastPollMs) < 50u)
        return keypadHeld;
    noInterrupts();
    keypadPending = false;
    interrupts();
    keypadLastPollMs = now;

    uint32_t state = 0;
    uint8_t raw = 0;
    int reads = 0;
    do {
        if (!readI2cRegister(SN7326_ADDRESS, 0x10, raw))
            return keypadHeld;
        int key = keyIndexFromRaw(raw);
        if (key >= 0 && (raw & SN7326_PRESSED) != 0)
            state |= WIPHONE_PRBOOM_KEY_MASK(key);
        ++reads;
    } while ((raw & SN7326_MORE) != 0 && reads < 32);
    keypadHeld = state;
    return keypadHeld;
}

extern "C" void WiPhonePrBoomToggleOverlay(void)
{
    overlayEnabled = !overlayEnabled;
}

extern "C" void WiPhonePrBoomSetTelemetry(uint32_t gametic,
                                           uint32_t skippedFrames)
{
    uint32_t now = micros();
    telemetryGametic = gametic;
    telemetrySkipped = skippedFrames;
    if (telemetryWindowStartUs == 0) {
        telemetryWindowStartUs = now;
        telemetryWindowGametic = gametic;
        return;
    }
    uint32_t elapsed = now - telemetryWindowStartUs;
    if (elapsed >= 1000000u) {
        gameTpsMilli = static_cast<uint32_t>(
            static_cast<uint64_t>(gametic - telemetryWindowGametic) *
            UINT64_C(1000000000) / elapsed);
        telemetryWindowStartUs = now;
        telemetryWindowGametic = gametic;
    }
}

extern "C" uint32_t WiPhonePrBoomCompletedFrames(void)
{
    return completedFrames;
}

extern "C" uint32_t WiPhonePrBoomVisualFpsMilli(void)
{
    return visualFpsMilli;
}

extern "C" uint32_t WiPhonePrBoomGameTpsMilli(void)
{
    return gameTpsMilli;
}

extern "C" uint32_t WiPhonePrBoomLastStageUs(void)
{
    return lastStageUs;
}

extern "C" uint32_t WiPhonePrBoomLastConvertUs(void)
{
    return lastConvertUs;
}

extern "C" uint32_t WiPhonePrBoomLastDisplayUs(void)
{
    return lastDisplayUs;
}

extern "C" size_t WiPhonePrBoomDisplayWorkerStackFree(void)
{
    return displayWorkerStackFree;
}
