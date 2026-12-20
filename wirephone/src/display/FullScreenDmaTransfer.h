/*
 * Bounded reusable full-screen SPI DMA transfer pipeline.
 * The worker owns VSPI while active and reports only completed transfers.
 */
#pragma once

#include <Arduino.h>

class FullScreenDmaTransfer {
public:
  FullScreenDmaTransfer();
  ~FullScreenDmaTransfer();

  bool begin(const char*& error);
  bool begin(uint32_t spiClockHz, const char*& error);
  bool begin(uint16_t width, uint16_t height, uint32_t spiClockHz,
             const char*& error);
  bool submit(const uint8_t* frameBuffer, const char*& error);
  bool submitIndexed(const uint8_t* frameBuffer,
                     const uint16_t palette[256], const char*& error);
  bool poll(bool& completed, uint32_t& durationUs, const char*& error);
  bool wait(uint32_t timeoutMs, uint32_t& durationUs, const char*& error);
  bool isBusy() const;
  bool isWorkerStopped() const;
  bool isSafe() const;
  bool blocksDisplay() const;
  bool canRetryCleanup() const;
  void serviceSdRestore(uint32_t now);
  uint32_t lastCompletionAtUs() const;
  bool end(const char*& error, bool* completed = NULL,
           uint32_t* durationUs = NULL);

private:
  enum CommandType : uint8_t {
    COMMAND_FRAME,
    COMMAND_INDEXED,
    COMMAND_STOP
  };

  enum ResultType : uint8_t {
    RESULT_READY,
    RESULT_FRAME,
    RESULT_STOPPED,
    RESULT_ERROR
  };

  struct Command {
    CommandType type;
    const uint8_t* frameBuffer;
  };

  struct WorkerResult {
    ResultType type;
    int error;
    int cleanupError;
    uint32_t durationUs;
    uint32_t completedAtUs;
  };

  void* commandQueue;
  void* resultQueue;
  void* taskHandle;
  uint16_t frameWidth;
  uint16_t frameHeight;
  size_t frameBytes;
  uint16_t indexedPalette[256];
  bool active;
  bool busy;
  bool failed;
  bool terminalReceived;
  bool stopSent;
  int terminalError;
  int terminalCleanupError;
  uint32_t spiClockHz;
  uint32_t lastCompletedAt;
  bool poisoned;
  bool sdWasMounted;
  bool sdUnmounted;
  bool sdRestorePending;
  uint32_t sdRestoreRetryAtMs;

  static void taskEntry(void* argument);
  void worker();
  void rememberTerminal(const WorkerResult& result);
  void resetResources();
  bool restoreSd(const char*& error);
  const char* errorTag(int error) const;
};

void fullScreenDmaServicePendingSdRestore(uint32_t now);
bool fullScreenDmaReserveCoexistenceMemory(size_t bytes);
