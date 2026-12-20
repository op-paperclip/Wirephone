#pragma once

#include <stddef.h>
#include <stdint.h>

class DoomRuntime {
public:
  static bool start(const char*& error);
  static bool stop(uint32_t timeoutMs, const char*& error);
  static bool isRunning();
  static bool isStopped();
  static bool hasFailed();
  static const char* failure();
  static uint8_t* screen();
  static bool framebufferGuardsValid();
  static size_t stackFree();

  static void reportFatal(const char* message) __attribute__((noreturn));

private:
  static bool prepare(const char*& error);
  static void taskEntry(void* argument);
};
