#!/usr/bin/env python3
"""Compute host-safe SYSSTD240V1 CRC candidates without freezing them."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
from typing import Any, Iterable

from profile_v1_generated import PROFILE

ROOT = Path(__file__).resolve().parents[2]
MASK32 = 0xFFFFFFFF
MASK64 = 0xFFFFFFFFFFFFFFFF


class Crc32:
    """Streaming reflected IEEE CRC32 with canonical benchmark serializers."""

    def __init__(self) -> None:
        self.state = 0xFFFFFFFF

    def add_bytes(self, data: bytes | bytearray) -> None:
        for value in data:
            self.state ^= value
            for _ in range(8):
                self.state = ((self.state >> 1) ^
                              (0xEDB88320 if self.state & 1 else 0))

    def add_u16(self, value: int) -> None:
        self.add_bytes(struct.pack("<H", value & 0xFFFF))

    def add_i16(self, value: int) -> None:
        self.add_u16(value)

    def add_u32(self, value: int) -> None:
        self.add_bytes(struct.pack("<I", value & MASK32))

    def add_i32(self, value: int) -> None:
        self.add_u32(value)

    def add_u64(self, value: int) -> None:
        self.add_bytes(struct.pack("<Q", value & MASK64))

    def add_i64(self, value: int) -> None:
        self.add_u64(value)

    def finish(self) -> int:
        return self.state ^ 0xFFFFFFFF


def integer(value: Any) -> int:
    return int(value, 0) if isinstance(value, str) else int(value)


def xorshift32(state: int) -> int:
    state ^= (state << 13) & MASK32
    state ^= state >> 17
    state ^= (state << 5) & MASK32
    return state & MASK32


def rotate_left(value: int, count: int) -> int:
    count &= 31
    value &= MASK32
    if count == 0:
        return value
    return ((value << count) | (value >> (32 - count))) & MASK32


def signed_upper_16(value: int) -> int:
    value >>= 16
    return value - 0x10000 if value >= 0x8000 else value


def crc_int_result(result: tuple[int, int]) -> int:
    crc = Crc32()
    crc.add_u32(result[0])
    crc.add_u32(result[1])
    return crc.finish()


def int_mix(seed: int, iterations: int) -> tuple[int, int]:
    config = PROFILE["workloads"]["int_mix"]
    state = seed
    accumulator = seed ^ 0xA5A5A5A5
    multiplier = integer(config["multiplier"])
    increment = integer(config["increment"])
    for index in range(iterations):
        state = xorshift32(state)
        mixed = (state * multiplier + increment) & MASK32
        rotation = (state >> 27) + 1
        accumulator = (rotate_left(accumulator ^ mixed, rotation) +
                       state + index) & MASK32
    return state, accumulator


def q16_fir() -> tuple[int, dict[str, Any]]:
    config = PROFILE["workloads"]["q16_fir"]
    count = next(test["workload_units"] for test in PROFILE["standard"]["tests"]
                 if test["symbol"] == "CPU_Q16_FIR")
    seed = integer(config["seed"])
    rolling = 0x31415926
    total = 0
    saturations = 0
    history = [0] * 16
    position = 0
    coefficients = [integer(value) for value in config["coefficients_q16"]]
    for sample_index in range(count):
        seed = xorshift32(seed)
        history[position] = signed_upper_16(seed)
        accumulator = sum(history[(position - tap) & 15] * coefficient
                          for tap, coefficient in enumerate(coefficients))
        if accumulator >= 0:
            output = (accumulator + 0x8000) >> 16
        else:
            output = -(((-accumulator) + 0x8000) >> 16)
        if output > 0x7FFFFFFF:
            output = 0x7FFFFFFF
            saturations += 1
        elif output < -0x80000000:
            output = -0x80000000
            saturations += 1
        total += output
        rolling = (rotate_left(rolling, 5) ^ (output & MASK32) ^
                   sample_index) & MASK32
        position = (position + 1) & 15
    crc = Crc32()
    crc.add_u32(seed)
    crc.add_u32(rolling)
    crc.add_i64(total)
    crc.add_u32(saturations)
    for value in history:
        crc.add_i32(value)
    return crc.finish(), {
        "final_seed": seed,
        "rolling": rolling,
        "sum": total,
        "saturations": saturations,
    }


def pseudo_random_bytes(length: int, seed: int) -> bytearray:
    result = bytearray(length)
    for index in range(length):
        seed = xorshift32(seed)
        result[index] = seed >> 24
    return result


def crc_memory(data: bytes | bytearray, sink: int) -> int:
    crc = Crc32()
    crc.add_bytes(data)
    crc.add_u32(sink)
    return crc.finish()


def sequential_memory(length: int, seed: int, traffic: int) -> tuple[bytearray, int]:
    data = bytearray(length)
    passes = traffic // (length * 2)
    sink = seed ^ 0xC3C3C3C3
    for current_pass in range(passes):
        phase = (seed + current_pass * 17) & 0xFF
        data[:] = bytes((phase + index * 29) & 0xFF
                        for index in range(length))
        sample = data[(current_pass * 131) % length]
        sink = rotate_left((sink + sum(data)) & MASK32, 3) ^ sample
    return data, sink & MASK32


def copy_sink(source: bytes | bytearray, copies: int) -> int:
    sink = 0x5A5AA5A5
    length = len(source)
    for current_copy in range(copies):
        sink = rotate_left(sink, 1) ^ source[(current_copy * 131) % length]
    return sink & MASK32


def chunked_memory(source: bytes | bytearray, destination_length: int,
                   traffic: int, chunk: int) -> tuple[bytearray, int]:
    destination = bytearray(destination_length)
    copies = traffic // chunk
    sink = 0xA55A3CC3
    for current_copy in range(copies):
        source_offset = (current_copy * chunk) % len(source)
        destination_offset = (current_copy * chunk) % destination_length
        destination[destination_offset:destination_offset + chunk] = \
            source[source_offset:source_offset + chunk]
        sink = rotate_left(sink, 1) ^ destination[
            destination_offset + current_copy % chunk]
    return destination, sink & MASK32


def memory_candidates() -> dict[str, int]:
    config = PROFILE["workloads"]["memory"]
    internal = config["internal_buffer_bytes"]
    psram = config["psram_buffer_bytes"]
    chunk = config["chunk_bytes"]
    seed = integer(config["seed"])
    tests = {test["symbol"]: test for test in PROFILE["standard"]["tests"]}
    ids = {symbol: test["id"] for symbol, test in tests.items()}
    traffic = {symbol: tests[symbol]["workload_units"] for symbol in
               ("MEMORY_INTERNAL_SEQUENTIAL", "MEMORY_INTERNAL_MEMCPY",
                "MEMORY_PSRAM_SEQUENTIAL", "MEMORY_PSRAM_MEMCPY",
                "MEMORY_INTERNAL_TO_PSRAM", "MEMORY_PSRAM_TO_INTERNAL")}
    result: dict[str, int] = {}

    data, sink = sequential_memory(
        internal, seed ^ 0x0201, traffic["MEMORY_INTERNAL_SEQUENTIAL"])
    result["MEMORY_INTERNAL_SEQUENTIAL"] = crc_memory(data, sink)

    source = pseudo_random_bytes(internal, seed ^ ids["MEMORY_INTERNAL_MEMCPY"])
    sink = copy_sink(
        source, traffic["MEMORY_INTERNAL_MEMCPY"] // internal)
    result["MEMORY_INTERNAL_MEMCPY"] = crc_memory(source, sink)

    data, sink = sequential_memory(
        psram, seed ^ 0x0203, traffic["MEMORY_PSRAM_SEQUENTIAL"])
    result["MEMORY_PSRAM_SEQUENTIAL"] = crc_memory(data, sink)

    source = pseudo_random_bytes(psram, seed ^ ids["MEMORY_PSRAM_MEMCPY"])
    sink = copy_sink(source, traffic["MEMORY_PSRAM_MEMCPY"] // psram)
    result["MEMORY_PSRAM_MEMCPY"] = crc_memory(source, sink)

    source = pseudo_random_bytes(internal, seed ^ ids["MEMORY_INTERNAL_TO_PSRAM"])
    data, sink = chunked_memory(
        source, psram, traffic["MEMORY_INTERNAL_TO_PSRAM"], chunk)
    result["MEMORY_INTERNAL_TO_PSRAM"] = crc_memory(data, sink)

    source = pseudo_random_bytes(psram, seed ^ ids["MEMORY_PSRAM_TO_INTERNAL"])
    data, sink = chunked_memory(
        source, internal, traffic["MEMORY_PSRAM_TO_INTERNAL"], chunk)
    result["MEMORY_PSRAM_TO_INTERNAL"] = crc_memory(data, sink)
    return result


def pcm_vector() -> list[int]:
    config = PROFILE["workloads"]["codec"]
    state = integer(config["pcm_seed"])
    result = []
    for _ in range(config["pcm_samples"]):
        state = xorshift32(state)
        result.append(signed_upper_16(state))
    return result


def alaw_encode(sample: int) -> int:
    value = ((~sample) >> 4) if sample < 0 else sample >> 4
    if value > 15:
        exponent = 1
        while value > 31:
            value >>= 1
            exponent += 1
        value -= 16
        value += exponent << 4
    if sample >= 0:
        value |= 0x80
    return (value ^ 0x55) & 0xFF


def alaw_decode(code: int) -> int:
    value = (code ^ 0x55) & 0x7F
    exponent = value >> 4
    mantissa = value & 0x0F
    if exponent > 0:
        mantissa += 16
    mantissa = (mantissa << 4) + 8
    if exponent > 1:
        mantissa <<= exponent - 1
    return mantissa if code > 127 else -mantissa


def ulaw_encode(sample: int) -> int:
    absolute = (((~sample) >> 2) + 33) if sample < 0 else (sample >> 2) + 33
    absolute = min(absolute, 0x1FFF)
    probe = absolute >> 6
    segment = 1
    while probe != 0:
        segment += 1
        probe >>= 1
    high = 8 - segment
    low = 15 - ((absolute >> segment) & 15)
    result = (high << 4) | low
    if sample >= 0:
        result |= 0x80
    return result & 0xFF


def ulaw_decode(code: int) -> int:
    sign = -1 if code < 0x80 else 1
    mantissa = ~code
    exponent = (mantissa >> 4) & 7
    segment = exponent + 1
    mantissa &= 15
    step = 4 << segment
    return sign * ((0x80 << exponent) + step * mantissa + step // 2 - 4 * 33)


def crc_codec(encoded: bytes | bytearray, decoded: Iterable[int]) -> int:
    decoded_list = list(decoded)
    crc = Crc32()
    crc.add_u32(len(encoded))
    crc.add_u32(len(decoded_list))
    crc.add_bytes(encoded)
    for sample in decoded_list:
        crc.add_i16(sample)
    return crc.finish()


def g711_candidates(pcm: list[int]) -> dict[str, int]:
    mulaw = bytes(ulaw_encode(sample) for sample in pcm)
    alaw = bytes(alaw_encode(sample) for sample in pcm)
    return {
        "CODEC_MULAW": crc_codec(mulaw, (ulaw_decode(value) for value in mulaw)),
        "CODEC_ALAW": crc_codec(alaw, (alaw_decode(value) for value in alaw)),
    }


def g722_candidate() -> int:
    compiler = shutil.which("cc") or shutil.which("gcc")
    if compiler is None:
        raise RuntimeError("a host C compiler is required for the G.722 API oracle")
    audio = ROOT / "src" / "audio"
    helper = r'''#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "g722_encoder.h"
#include "g722_decoder.h"

#define SAMPLES __SAMPLES__
static int16_t pcm[SAMPLES];
static uint8_t encoded[SAMPLES / 2];
static int16_t decoded[SAMPLES];

static uint32_t xs(uint32_t state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

static void put_u32(uint32_t value) {
  unsigned char bytes[4] = { value, value >> 8, value >> 16, value >> 24 };
  fwrite(bytes, 1, sizeof(bytes), stdout);
}

int main(void) {
  uint32_t state = 0xD00DFEEDu;
  G722_ENC_CTX encoder;
  G722_DEC_CTX decoder;
  int encoded_bytes;
  int decoded_samples;
  int i;
  memset(&encoder, 0, sizeof(encoder));
  memset(&decoder, 0, sizeof(decoder));
  encoder.bits_per_sample = 8;
  encoder.band[0].det = 32;
  encoder.band[1].det = 8;
  decoder.bits_per_sample = 8;
  decoder.band[0].det = 32;
  decoder.band[1].det = 8;
  for (i = 0; i < SAMPLES; ++i) {
    uint32_t upper;
    int32_t sample;
    state = xs(state);
    upper = state >> 16;
    sample = upper >= 0x8000u ? (int32_t)upper - 0x10000L : (int32_t)upper;
    pcm[i] = (int16_t)sample;
  }
  encoded_bytes = g722_encode(&encoder, pcm, SAMPLES, encoded);
  decoded_samples = g722_decode(&decoder, encoded, encoded_bytes, decoded);
  if (encoded_bytes != SAMPLES / 2 || decoded_samples != SAMPLES) return 2;
  put_u32((uint32_t)encoded_bytes);
  put_u32((uint32_t)decoded_samples);
  fwrite(encoded, 1, encoded_bytes, stdout);
  for (i = 0; i < decoded_samples; ++i) {
    unsigned char bytes[2] = { (uint16_t)decoded[i], (uint16_t)decoded[i] >> 8 };
    fwrite(bytes, 1, sizeof(bytes), stdout);
  }
  return ferror(stdout) ? 3 : 0;
}
'''
    samples = next(test["workload_units"]
                   for test in PROFILE["standard"]["tests"]
                   if test["symbol"] == "CODEC_G722")
    helper = helper.replace("__SAMPLES__", str(samples))
    with tempfile.TemporaryDirectory(prefix="system-benchmark-oracle-") as temp:
        temp_path = Path(temp)
        source = temp_path / "g722_oracle.c"
        executable = temp_path / "g722_oracle"
        source.write_text(helper, encoding="utf-8")
        command = [
            compiler, "-std=c99", "-O2", "-I", str(audio), str(source),
            str(audio / "g722_encoder.c"), str(audio / "g722_decoder.c"),
            "-o", str(executable),
        ]
        compiled = subprocess.run(command, capture_output=True, text=True)
        if compiled.returncode != 0:
            raise RuntimeError("G.722 host oracle compile failed: " + compiled.stderr.strip())
        output = subprocess.run([str(executable)], capture_output=True, check=True).stdout
    encoded_bytes, decoded_samples = struct.unpack_from("<II", output)
    expected_size = 8 + encoded_bytes + decoded_samples * 2
    if len(output) != expected_size:
        raise RuntimeError("G.722 host oracle emitted an invalid result size")
    crc = Crc32()
    crc.add_bytes(output)
    return crc.finish()


def storage_blob() -> bytes:
    config = PROFILE["workloads"]["storage"]
    result = bytearray(config["magic_ascii"].encode("ascii"))
    state = integer(config["seed"])
    while len(result) < config["blob_bytes"]:
        state = xorshift32(state)
        result.append(state >> 24)
    return bytes(result)


def storage_candidate() -> int:
    config = PROFILE["workloads"]["storage"]
    blob = storage_blob()
    crc = Crc32()
    for _ in range(config["read_repetitions"]):
        crc.add_bytes(blob)
    return crc.finish()


def log2_q24(value: int) -> int:
    integer_part = value.bit_length() - 1
    normalized = value << (31 - integer_part)
    fraction = 0
    for bit in range(24):
        normalized = (normalized * normalized) >> 31
        if normalized >= 1 << 32:
            normalized >>= 1
            fraction |= 1 << (23 - bit)
    return (integer_part << 24) | fraction


def exp2_q24(value: int) -> int:
    integer_part = value >> 24
    fraction = value & ((1 << 24) - 1)
    q31 = 1 << 31
    constants = [integer(item) for item in
                 PROFILE["scoring"]["exp2_fraction_q31"]]
    for bit, constant in enumerate(constants):
        if fraction & (1 << (23 - bit)):
            q31 = (q31 * constant + (1 << 30)) >> 31
    return ((q31 << integer_part) + (1 << 30)) >> 31


def geometric_mean(values: Iterable[int]) -> int:
    items = list(values)
    max_score = PROFILE["scoring"]["max_score"]
    if (not items or len(items) > 6 or
            any(value <= 0 or value > max_score for value in items)):
        raise ValueError("geomean requires one to six in-range positive values")
    average = (sum(log2_q24(value) for value in items) + len(items) // 2) // len(items)
    result = exp2_q24(average)
    if result <= 0 or result > max_score:
        raise ValueError("geomean result is outside the profile range")
    return result


def individual_score(reference_us: int, median_us: int) -> int:
    if reference_us <= 0 or median_us <= 0:
        raise ValueError("score times must be positive")
    result = (reference_us * PROFILE["scoring"]["score_scale"] +
              median_us // 2) // median_us
    if result <= 0 or result > PROFILE["scoring"]["max_score"]:
        raise ValueError("score is outside the profile range")
    return result


def candidates() -> dict[str, dict[str, Any]]:
    tests = PROFILE["standard"]["tests"]
    by_symbol: dict[str, dict[str, Any]] = {}
    int_config = PROFILE["workloads"]["int_mix"]
    iterations = next(test["workload_units"] for test in tests
                      if test["symbol"] == "CPU_INT_MIX")
    int_result = int_mix(integer(int_config["seed"]), iterations)
    by_symbol["CPU_INT_MIX"] = {"crc32": crc_int_result(int_result), "method": "PYTHON"}

    q16_crc, q16_details = q16_fir()
    by_symbol["CPU_Q16_FIR"] = {
        "crc32": q16_crc, "method": "PYTHON", "details": q16_details
    }

    dual = PROFILE["workloads"]["dual_int_mix"]
    core0 = int_mix(integer(dual["core0_seed"]), dual["iterations_per_core"])
    core1 = int_mix(integer(dual["core1_seed"]), dual["iterations_per_core"])
    crc = Crc32()
    for state, accumulator in (core0, core1):
        crc.add_u32(state)
        crc.add_u32(accumulator)
    by_symbol["CPU_DUAL_INT_MIX"] = {"crc32": crc.finish(), "method": "PYTHON"}

    for symbol, candidate_crc in memory_candidates().items():
        by_symbol[symbol] = {"crc32": candidate_crc, "method": "PYTHON"}

    pcm = pcm_vector()
    for symbol, candidate_crc in g711_candidates(pcm).items():
        by_symbol[symbol] = {"crc32": candidate_crc, "method": "PYTHON"}
    by_symbol["CODEC_G722"] = {
        "crc32": g722_candidate(),
        "method": "HOST_EXISTING_C_API",
    }
    by_symbol["STORAGE_FLASH_READ"] = {
        "crc32": storage_candidate(),
        "method": "PYTHON",
    }

    result: dict[str, dict[str, Any]] = {}
    for test in tests:
        symbol = test["symbol"]
        if test["oracle"] == "TARGET_ONLY":
            result[symbol] = {
                "id": test["id"],
                "oracle": "TARGET_ONLY",
                "candidate_crc32": None,
                "reason": "requires ESP32 IEEE output or target renderer/transfer semantics",
                "profile_golden_state": test["golden_state"],
            }
        else:
            candidate = by_symbol[symbol]
            result[symbol] = {
                "id": test["id"],
                "oracle": "HOST_SAFE",
                "candidate_crc32": f"0x{candidate['crc32']:08X}",
                "method": candidate["method"],
                "profile_golden_state": test["golden_state"],
            }
            if "details" in candidate:
                result[symbol]["details"] = candidate["details"]
    return result


def official_pass_allowed() -> bool:
    tests = PROFILE["standard"]["tests"]
    return (
        PROFILE["standard"]["freeze_state"] == "FROZEN"
        and all(test["golden_state"] == "FROZEN"
                and test["expected_crc32"] is not None
                and test["reference_time_us"] is not None
                and integer(test["reference_time_us"]) > 0
                for test in tests)
    )


def report() -> dict[str, Any]:
    return {
        "profile_id": PROFILE["standard"]["id"],
        "profile_crc32": PROFILE["generated"]["standard_profile_crc32"],
        "freeze_state": PROFILE["standard"]["freeze_state"],
        "official_pass_allowed": official_pass_allowed(),
        "note": "Candidates do not freeze profile_v1.json; target calibration is still mandatory.",
        "tests": candidates(),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="emit canonical JSON")
    args = parser.parse_args()
    result = report()
    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print(f"{result['profile_id']} {result['freeze_state']} "
              f"profile_crc={result['profile_crc32']}")
        for symbol, item in result["tests"].items():
            candidate = item["candidate_crc32"] or "TARGET_ONLY"
            print(f"{symbol:34s} {candidate:>11s}  {item['profile_golden_state']}")
        status = ("ENABLED BY FROZEN PROFILE" if result["official_pass_allowed"]
                  else "DISABLED (PRECALIBRATION)")
        print(f"OFFICIAL PASS: {status}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
