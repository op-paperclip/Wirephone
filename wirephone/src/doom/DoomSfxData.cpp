#include "DoomSfxData.h"

#include <stddef.h>

namespace {

struct DoomSfxEntry {
  char name[9];
  uint32_t offset;
  uint32_t sampleCount;
  uint32_t sampleRate;
};

struct DoomMusicEntry {
  char name[9];
  uint32_t offset;
  uint32_t length;
};

#ifdef WIPHONE_DOOM_EMBEDDED_SFX
#include "DoomSfxData.generated.h"
#else
static const uint8_t kDoomSfxPcm[1] = {0};
static const DoomSfxEntry kDoomSfxEntries[1] = {{"", 0, 0, 0}};
static const uint32_t kDoomSfxEntryCount = 0;
static const uint32_t kDoomSfxPcmBytes = 0;
static const uint8_t kDoomMusicBlob[1] = {0};
static const DoomMusicEntry kDoomMusicEntries[1] = {{"", 0, 0}};
static const uint32_t kDoomMusicEntryCount = 0;
static const uint32_t kDoomMusicBytes = 0;
#endif

bool namesEqual(const char* requested, const char stored[9]) {
  if (requested == nullptr)
    return false;

  if ((requested[0] == 'd' || requested[0] == 'D') &&
      (requested[1] == 's' || requested[1] == 'S')) {
    requested += 2;
  }

  for (size_t i = 0; i < 8; ++i) {
    char left = requested[i];
    char right = stored[i];
    if (left >= 'a' && left <= 'z')
      left = static_cast<char>(left - ('a' - 'A'));
    if (right >= 'a' && right <= 'z')
      right = static_cast<char>(right - ('a' - 'A'));
    if (left != right)
      return false;
    if (left == '\0')
      return true;
  }
  return requested[8] == '\0' && stored[8] == '\0';
}

}  // namespace

extern "C" bool WiPhoneDoomFindSfx(const char* name, const uint8_t** samples,
                                    uint32_t* sampleCount,
                                    uint32_t* sampleRate) {
  if (samples == nullptr || sampleCount == nullptr || sampleRate == nullptr)
    return false;

  for (uint32_t i = 0; i < kDoomSfxEntryCount; ++i) {
    const DoomSfxEntry& entry = kDoomSfxEntries[i];
    if (!namesEqual(name, entry.name))
      continue;
    if (entry.offset > kDoomSfxPcmBytes ||
        entry.sampleCount > kDoomSfxPcmBytes - entry.offset ||
        entry.sampleCount == 0 || entry.sampleRate == 0) {
      return false;
    }
    *samples = kDoomSfxPcm + entry.offset;
    *sampleCount = entry.sampleCount;
    *sampleRate = entry.sampleRate;
    return true;
  }
  return false;
}

extern "C" uint32_t WiPhoneDoomSfxCount(void) {
  return kDoomSfxEntryCount;
}

extern "C" uint32_t WiPhoneDoomSfxBytes(void) {
  return kDoomSfxPcmBytes;
}

extern "C" bool WiPhoneDoomFindMusic(const char* name, const uint8_t** data,
                                     uint32_t* length) {
  if (data == nullptr || length == nullptr)
    return false;

  for (uint32_t i = 0; i < kDoomMusicEntryCount; ++i) {
    const DoomMusicEntry& entry = kDoomMusicEntries[i];
    if (!namesEqual(name, entry.name))
      continue;
    if (entry.offset > kDoomMusicBytes ||
        entry.length > kDoomMusicBytes - entry.offset || entry.length == 0) {
      return false;
    }
    *data = kDoomMusicBlob + entry.offset;
    *length = entry.length;
    return true;
  }
  return false;
}

extern "C" uint32_t WiPhoneDoomMusicCount(void) {
  return kDoomMusicEntryCount;
}

extern "C" uint32_t WiPhoneDoomMusicBytes(void) {
  return kDoomMusicBytes;
}
