/*
 * Bounds-checked reader for Gravity Defied resources stored in flash.
 * The MRG format uses big-endian integers.
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

class GravityDataReader {
public:
  GravityDataReader(const uint8_t* data, size_t size)
    : data(data), size(size), position(0), valid(data != NULL && size != 0) {}

  bool isOpen() const {
    return valid;
  }

  bool good() const {
    return valid;
  }

  size_t length() const {
    return size;
  }

  bool setPos(size_t newPosition) {
    if (newPosition > size) {
      valid = false;
      return false;
    }
    position = newPosition;
    return true;
  }

  bool readU8(uint8_t& value) {
    if (!require(1)) {
      return false;
    }
    value = pgm_read_byte(data + position++);
    return true;
  }

  bool readI8(int8_t& value) {
    uint8_t raw;
    if (!readU8(raw)) {
      return false;
    }
    value = static_cast<int8_t>(raw);
    return true;
  }

  bool readI16(int16_t& value) {
    uint8_t hi;
    uint8_t lo;
    if (!readU8(hi) || !readU8(lo)) {
      return false;
    }
    value = static_cast<int16_t>((static_cast<uint16_t>(hi) << 8) | lo);
    return true;
  }

  bool readI32(int& value) {
    uint8_t bytes[4];
    for (size_t i = 0; i < sizeof(bytes); ++i) {
      if (!readU8(bytes[i])) {
        return false;
      }
    }
    uint32_t raw = (static_cast<uint32_t>(bytes[0]) << 24) |
                   (static_cast<uint32_t>(bytes[1]) << 16) |
                   (static_cast<uint32_t>(bytes[2]) << 8) |
                   bytes[3];
    value = static_cast<int32_t>(raw);
    return true;
  }

  bool readBytes(void* destination, size_t count) {
    if (!destination || !require(count)) {
      return false;
    }
    uint8_t* output = static_cast<uint8_t*>(destination);
    for (size_t i = 0; i < count; ++i) {
      output[i] = pgm_read_byte(data + position + i);
    }
    position += count;
    return true;
  }

  void invalidate() {
    valid = false;
  }

private:
  const uint8_t* data;
  size_t size;
  size_t position;
  bool valid;

  bool require(size_t count) {
    if (!valid || count > size - position) {
      valid = false;
      return false;
    }
    return true;
  }
};
