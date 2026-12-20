#include <stdint.h>
#include <string.h>

extern "C" {
#include "esp_err.h"
#include "esp_heap_caps_init.h"

extern uint8_t _wiphone_doom_ext_bss_start[];
extern uint8_t _wiphone_doom_ext_bss_end[];
}

namespace {

const uintptr_t MAPPED_PSRAM_START = 0x3F800000u;
const uintptr_t MAPPED_PSRAM_END = 0x3FC00000u;

} // namespace

extern "C" esp_err_t __wrap_esp_spiram_add_to_heapalloc(void)
{
  uintptr_t reservedStart =
      reinterpret_cast<uintptr_t>(_wiphone_doom_ext_bss_start);
  uintptr_t reservedEnd =
      reinterpret_cast<uintptr_t>(_wiphone_doom_ext_bss_end);
  if (reservedStart != MAPPED_PSRAM_START || reservedEnd <= reservedStart ||
      reservedEnd >= MAPPED_PSRAM_END) {
    return ESP_ERR_INVALID_STATE;
  }

  memset(_wiphone_doom_ext_bss_start, 0, reservedEnd - reservedStart);
  uintptr_t heapStart = (reservedEnd + 7u) & ~static_cast<uintptr_t>(7u);
  return heap_caps_add_region(heapStart, MAPPED_PSRAM_END - 1u);
}
