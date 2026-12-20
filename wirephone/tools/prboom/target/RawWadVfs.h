#pragma once

#include <stddef.h>
#include <stdint.h>

namespace WiPhonePrBoom {
namespace RawWadVfs {

struct Config {
    uint32_t partitionAddress;
    uint32_t partitionSize;
    uint32_t wadAddress;
    uint32_t wadSize;
    uint8_t wadSha256[32];
};

bool mount(const Config& config, const char*& error);
bool unmount(const char*& error);
bool isMounted();

}  // namespace RawWadVfs
}  // namespace WiPhonePrBoom
