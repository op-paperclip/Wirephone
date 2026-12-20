#!/usr/bin/env python3
"""Generate immutable SYSSTD240V1 C++ and Python profile metadata."""

from __future__ import annotations

import argparse
import copy
import json
from pathlib import Path
import struct
import sys
from typing import Any, Iterable

ROOT = Path(__file__).resolve().parents[2]
SOURCE_JSON = Path(__file__).with_name("profile_v1.json")
CPP_DIR = ROOT / "src" / "system_benchmark"
HEADER = CPP_DIR / "SystemBenchmarkProfile.h"
SOURCE = CPP_DIR / "SystemBenchmarkProfile.cpp"
PYTHON_MIRROR = Path(__file__).with_name("profile_v1_generated.py")

EXPECTED_DOMAINS = ["CPU", "MEMORY", "CODEC", "GRAPHICS", "DISPLAY", "STORAGE"]
EXPECTED_DOMAIN_IDS = [1, 2, 3, 4, 5, 6]
EXPECTED_TESTS = [
    "CPU_INT_MIX",
    "CPU_Q16_FIR",
    "CPU_FLOAT_POLY",
    "CPU_DOUBLE_POLY",
    "CPU_DUAL_INT_MIX",
    "MEMORY_INTERNAL_SEQUENTIAL",
    "MEMORY_INTERNAL_MEMCPY",
    "MEMORY_PSRAM_SEQUENTIAL",
    "MEMORY_PSRAM_MEMCPY",
    "MEMORY_INTERNAL_TO_PSRAM",
    "MEMORY_PSRAM_TO_INTERNAL",
    "CODEC_MULAW",
    "CODEC_ALAW",
    "CODEC_G722",
    "GRAPHICS_SCENES",
    "DISPLAY_PUSH",
    "STORAGE_FLASH_READ",
]
EXPECTED_TEST_IDS = [
    0x0101, 0x0102, 0x0103, 0x0104, 0x0105,
    0x0201, 0x0202, 0x0203, 0x0204, 0x0205, 0x0206,
    0x0301, 0x0302, 0x0303, 0x0401, 0x0501, 0x0601,
]
EXPECTED_DIAGNOSTICS = [
    "PASSIVE_TELEMETRY",
    "SPIFFS_SCRATCH",
    "SD_SCRATCH",
    "RAW_VSPI_LCD_DMA",
    "WIFI_FRAMED_ECHO",
    "AUDIO_SKIP_UNSAFE_RESTORE",
]
EXPECTED_DIAGNOSTIC_MASKS = [0, 1, 2, 4, 8, 0]
EXPECTED_DIAGNOSTIC_PERMISSIONS = [
    "always", "spiffs", "sd", "dma", "network", "always"
]

WIPHONE_LICENSE = """/*
Copyright © 2019, 2020, 2021, 2022 HackEDA, Inc.
Licensed under the WiPhone Public License v.1.0 (the \"License\"); you
may not use this file except in compliance with the License. You may
obtain a copy of the License at
https://wiphone.io/WiPhone_Public_License_v1.0.txt.

Unless required by applicable law or agreed to in writing, software,
hardware or documentation distributed under the License is distributed
on an \"AS IS\" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND,
either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/
"""


def integer(value: Any) -> int:
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        return int(value, 0)
    raise TypeError(f"integer value expected, got {value!r}")


def u8(value: int) -> bytes:
    return struct.pack("<B", value)


def u16(value: int) -> bytes:
    return struct.pack("<H", value)


def u32(value: int) -> bytes:
    return struct.pack("<I", value & 0xFFFFFFFF)


def u64(value: int) -> bytes:
    return struct.pack("<Q", value & 0xFFFFFFFFFFFFFFFF)


def text(value: str) -> bytes:
    encoded = value.encode("ascii")
    if len(encoded) > 0xFFFF:
        raise ValueError("profile text field is too long")
    return u16(len(encoded)) + encoded


def crc32_ieee(chunks: Iterable[bytes]) -> int:
    state = 0xFFFFFFFF
    for chunk in chunks:
        for value in chunk:
            state ^= value
            for _ in range(8):
                state = (state >> 1) ^ (0xEDB88320 if state & 1 else 0)
    return state ^ 0xFFFFFFFF


def xorshift32(state: int) -> int:
    state ^= (state << 13) & 0xFFFFFFFF
    state ^= state >> 17
    state ^= (state << 5) & 0xFFFFFFFF
    return state & 0xFFFFFFFF


def storage_blob(profile: dict[str, Any]) -> bytes:
    config = profile["workloads"]["storage"]
    size = integer(config["blob_bytes"])
    magic = config["magic_ascii"].encode("ascii")
    if len(magic) > size:
        raise ValueError("storage magic exceeds blob size")
    result = bytearray(magic)
    state = integer(config["seed"])
    while len(result) < size:
        state = xorshift32(state)
        result.append((state >> 24) & 0xFF)
    return bytes(result)


def flash_mode_code(name: str) -> int:
    modes = {"QIO": 0, "QOUT": 1, "DIO": 2, "DOUT": 3}
    try:
        return modes[name]
    except KeyError as error:
        raise ValueError(f"unsupported flash mode {name!r}") from error


def freeze_code(name: str) -> int:
    return {"PRECALIBRATION": 0, "FROZEN": 1}[name]


def oracle_code(name: str) -> int:
    return {"HOST_SAFE": 0, "TARGET_ONLY": 1}[name]


def golden_code(name: str) -> int:
    return {"PRECALIBRATION": 0, "FROZEN": 1}[name]


def validate(profile: dict[str, Any]) -> None:
    standard = profile["standard"]
    domains = standard["domains"]
    tests = standard["tests"]
    workloads = profile["workloads"]

    if profile.get("schema") != 1:
        raise ValueError("only profile schema 1 is supported")
    if standard["id"] != "SYSSTD240V1":
        raise ValueError("standard profile ID changed")
    if profile["extended"]["id"] != "SYSEXT240V1":
        raise ValueError("extended profile ID changed")
    if profile["extended"]["standard_core_id"] != standard["id"]:
        raise ValueError("extended profile must reference the exact standard core")
    if standard["warmups"] != 1 or standard["repetitions"] != 9:
        raise ValueError("SYSSTD240V1 requires one warmup and nine repetitions")
    if [item["symbol"] for item in domains] != EXPECTED_DOMAINS:
        raise ValueError("domain order differs from the SYSSTD240V1 contract")
    if [item["id"] for item in domains] != EXPECTED_DOMAIN_IDS:
        raise ValueError("domain numeric IDs differ from the SYSSTD240V1 enum contract")
    if [item["symbol"] for item in tests] != EXPECTED_TESTS:
        raise ValueError("test order differs from the SYSSTD240V1 contract")
    if [item["id"] for item in tests] != EXPECTED_TEST_IDS:
        raise ValueError("test numeric IDs differ from the SYSSTD240V1 enum contract")
    diagnostics = profile["extended"]["diagnostics"]
    if [item.get("identifier") for item in diagnostics] != EXPECTED_DIAGNOSTICS:
        raise ValueError("extended diagnostic order changed")
    if [item.get("mask_bit") for item in diagnostics] != EXPECTED_DIAGNOSTIC_MASKS:
        raise ValueError("extended diagnostic mask contract changed")
    if [item.get("permission") for item in diagnostics] != EXPECTED_DIAGNOSTIC_PERMISSIONS:
        raise ValueError("extended diagnostic permission contract changed")
    if any(not isinstance(item.get("reports_bytes"), bool) for item in diagnostics):
        raise ValueError("extended diagnostic reports_bytes must be boolean")
    if len({item["id"] for item in tests}) != len(tests):
        raise ValueError("test IDs must be unique")
    domain_symbols = {item["symbol"] for item in domains}
    if any(item["domain"] not in domain_symbols for item in tests):
        raise ValueError("test references an unknown domain")
    if not standard.get("serialization_contract") or not standard.get("work_crc_contract"):
        raise ValueError("canonical serialization contracts must be named")
    if any(not item.get("output_contract") for item in tests):
        raise ValueError("every test must name its output serialization contract")
    if any(item["golden_state"] == "FROZEN" and item["expected_crc32"] is None
           for item in tests):
        raise ValueError("a frozen golden must have an expected CRC")
    hardware = standard["hardware"]
    hardware_crcs = hardware.get("supported_hardware_crc32", [])
    if len(hardware_crcs) > 0xFF or any(
            not 0 < integer(value) <= 0xFFFFFFFF for value in hardware_crcs):
        raise ValueError("hardware CRC allowlist must contain non-zero uint32 values")
    if len({integer(value) for value in hardware_crcs}) != len(hardware_crcs):
        raise ValueError("hardware CRC allowlist contains duplicates")
    if standard["freeze_state"] == "FROZEN":
        if any(item["golden_state"] != "FROZEN" for item in tests):
            raise ValueError("a frozen profile cannot contain precalibration goldens")
        if any(item["reference_time_us"] is None or
               not 0 < integer(item["reference_time_us"]) <= 0xFFFFFFFF
               for item in tests):
            raise ValueError("a frozen profile requires positive uint32 reference times")
        if not hardware_crcs:
            raise ValueError("a frozen profile requires compatible hardware CRCs")
    elif any(item["golden_state"] != "PRECALIBRATION" or
             item["expected_crc32"] is not None or
             item["reference_time_us"] is not None for item in tests):
        raise ValueError("precalibration profile must not contain frozen metadata")
    hardware = standard["hardware"]
    if hardware["frame_bytes"] != hardware["frame_width"] * hardware["frame_height"] * 2:
        raise ValueError("RGB565 frame byte count is inconsistent")
    memory = workloads["memory"]
    if memory.get("traffic_contract") != "PER_TEST_WORKLOAD_UNITS_V1":
        raise ValueError("memory traffic contract changed")
    internal = integer(memory["internal_buffer_bytes"])
    psram = integer(memory["psram_buffer_bytes"])
    chunk = integer(memory["chunk_bytes"])
    memory_traffic = {
        symbol: test_workload_units(profile, symbol)
        for symbol in EXPECTED_TESTS[5:11]
    }
    if memory_traffic["MEMORY_INTERNAL_SEQUENTIAL"] % (2 * internal) != 0:
        raise ValueError("internal sequential traffic is not an exact pass count")
    if memory_traffic["MEMORY_INTERNAL_MEMCPY"] % internal != 0:
        raise ValueError("internal memcpy traffic is not an exact copy count")
    if memory_traffic["MEMORY_PSRAM_SEQUENTIAL"] % (2 * psram) != 0:
        raise ValueError("PSRAM sequential traffic is not an exact pass count")
    if memory_traffic["MEMORY_PSRAM_MEMCPY"] % psram != 0:
        raise ValueError("PSRAM memcpy traffic is not an exact copy count")
    if any(memory_traffic[symbol] % chunk != 0 for symbol in
           ("MEMORY_INTERNAL_TO_PSRAM", "MEMORY_PSRAM_TO_INTERNAL")):
        raise ValueError("chunked memory traffic is not integral")
    storage = workloads["storage"]
    if (integer(storage["blob_bytes"]) * integer(storage["read_repetitions"]) !=
            test_workload_units(profile, "STORAGE_FLASH_READ")):
        raise ValueError("storage workload bytes are inconsistent")
    if integer(storage["blob_bytes"]) % integer(storage["read_chunk_bytes"]) != 0:
        raise ValueError("storage chunk size must divide the immutable blob")
    if len(workloads["q16_fir"]["coefficients_q16"]) != 16:
        raise ValueError("Q16 FIR must contain exactly 16 taps")
    if len(workloads["float_poly"]["coefficient_bits"]) != 8:
        raise ValueError("float polynomial must have degree seven")
    if len(workloads["double_poly"]["coefficient_bits"]) != 8:
        raise ValueError("double polynomial must have degree seven")
    graphics = workloads["graphics"]
    if (not 1 <= graphics["scene_count"] <= 16 or
            len(graphics["scene_seeds"]) != graphics["scene_count"] or
            test_workload_units(profile, "GRAPHICS_SCENES") !=
            graphics["scene_count"]):
        raise ValueError("graphics scene count is inconsistent")
    for key in ("primitive_count", "x_modulus", "x_bias", "y_modulus",
                "y_bias", "rectangle_min", "rectangle_span",
                "circle_min", "circle_span"):
        if integer(graphics[key]) <= 0:
            raise ValueError(f"graphics parameter {key!r} must be positive")
    if not graphics.get("label_ascii") or not graphics.get("render_contract"):
        raise ValueError("graphics renderer contract must be named")
    if not workloads["storage"].get("mapping_contract"):
        raise ValueError("storage mapping contract must be named")
    if len(profile["scoring"]["exp2_fraction_q31"]) != 24:
        raise ValueError("geomean exp2 table must contain 24 constants")
    for key in ("individual_algorithm", "algorithm", "domain_weighting",
                "global_weighting"):
        if not profile["scoring"].get(key):
            raise ValueError(f"scoring contract {key!r} must be named")


def standard_profile_bytes(profile: dict[str, Any], blob: bytes) -> bytes:
    standard = profile["standard"]
    hardware = standard["hardware"]
    workloads = profile["workloads"]
    scoring = profile["scoring"]
    domains_by_symbol = {item["symbol"]: item for item in standard["domains"]}
    chunks: list[bytes] = [b"SBP1", text(standard["id"])]
    chunks.extend((u8(freeze_code(standard["freeze_state"])),
                   u8(standard["warmups"]), u8(standard["repetitions"]),
                   text(standard["serialization_contract"]),
                   text(standard["work_crc_contract"])))
    chunks.extend((
        u16(hardware["cpu_mhz"]), u8(hardware["core_count"]),
        u8(1 if hardware["psram_required"] else 0),
        u16(hardware["frame_width"]), u16(hardware["frame_height"]),
        text(hardware["pixel_format"]), u32(hardware["frame_bytes"]),
        u32(hardware["flash_hz"]), u8(flash_mode_code(hardware["flash_mode"])),
        u32(hardware["tft_spi_hz"]),
    ))
    hardware_crcs = hardware.get("supported_hardware_crc32", [])
    chunks.append(u8(len(hardware_crcs)))
    chunks.extend(u32(integer(value)) for value in hardware_crcs)
    chunks.append(u8(len(standard["domains"])))
    for domain in standard["domains"]:
        first, count = domain_test_layout(profile, domain["symbol"])
        chunks.extend((u8(domain["id"]), text(domain["name"]),
                       u8(first), u8(count)))
    chunks.append(u8(len(standard["tests"])))
    for test in standard["tests"]:
        chunks.extend((
            u16(test["id"]), u8(domains_by_symbol[test["domain"]]["id"]),
            text(test["name"]), text(test["unit"]), text(test["output_contract"]),
            u32(test["workload_units"]),
            u8(oracle_code(test["oracle"])), u8(golden_code(test["golden_state"])),
            u32(0 if test["expected_crc32"] is None else integer(test["expected_crc32"])),
            u32(0 if test["reference_time_us"] is None else integer(test["reference_time_us"])),
        ))
    int_mix = workloads["int_mix"]
    chunks.extend((u32(integer(int_mix["seed"])), u32(integer(int_mix["multiplier"])),
                   u32(integer(int_mix["increment"]))))
    dual = workloads["dual_int_mix"]
    chunks.extend((u32(integer(dual["core0_seed"])), u32(integer(dual["core1_seed"])),
                   u32(dual["iterations_per_core"])))
    q16 = workloads["q16_fir"]
    chunks.extend((u32(integer(q16["seed"])), u8(q16["taps"])))
    chunks.extend(u32(integer(value)) for value in q16["coefficients_q16"])
    float_poly = workloads["float_poly"]
    chunks.append(u32(integer(float_poly["seed"])))
    chunks.extend(u32(integer(value)) for value in float_poly["coefficient_bits"])
    double_poly = workloads["double_poly"]
    chunks.append(u32(integer(double_poly["seed"])))
    chunks.extend(u64(integer(value)) for value in double_poly["coefficient_bits"])
    memory = workloads["memory"]
    chunks.extend((u32(memory["internal_buffer_bytes"]), u32(memory["psram_buffer_bytes"]),
                   text(memory["traffic_contract"]), u32(memory["chunk_bytes"]),
                   u32(integer(memory["seed"]))))
    codec = workloads["codec"]
    chunks.extend((u32(codec["pcm_samples"]), u32(integer(codec["pcm_seed"])),
                   u32(codec["g722_rate"]), u32(codec["g722_options"])))
    graphics = workloads["graphics"]
    chunks.extend((u8(graphics["scene_count"]),
                   u8(graphics["primitive_count"]),
                   u16(graphics["x_modulus"]), u16(graphics["x_bias"]),
                   u16(graphics["y_modulus"]), u16(graphics["y_bias"]),
                   u16(graphics["rectangle_min"]), u16(graphics["rectangle_span"]),
                   u16(graphics["circle_min"]), u16(graphics["circle_span"]),
                   text(graphics["label_ascii"]), text(graphics["render_contract"])))
    chunks.extend(u32(integer(value)) for value in graphics["scene_seeds"])
    storage = workloads["storage"]
    chunks.extend((u32(storage["blob_bytes"]), u32(storage["read_repetitions"]),
                   u32(storage["read_chunk_bytes"]), u32(integer(storage["seed"])),
                   text(storage["magic_ascii"]), text(storage["mapping_contract"]), blob))
    chunks.extend((text(scoring["individual_algorithm"]),
                   text(scoring["algorithm"]),
                   text(scoring["domain_weighting"]),
                   text(scoring["global_weighting"]),
                   u32(scoring["score_scale"]), u32(scoring["max_score"])))
    chunks.extend(u32(integer(value)) for value in scoring["exp2_fraction_q31"])
    vectors = scoring["geomean_unit_vectors"]
    chunks.append(u8(len(vectors)))
    for vector in vectors:
        chunks.append(u8(len(vector["values"])))
        chunks.extend(u32(value) for value in vector["values"])
        chunks.append(u32(vector["expected"]))
    return b"".join(chunks)


def extended_profile_bytes(profile: dict[str, Any]) -> bytes:
    extended = profile["extended"]
    chunks = [b"SBX1", text(extended["id"]), text(extended["standard_core_id"]),
              u8(len(extended["diagnostics"]))]
    for item in extended["diagnostics"]:
        chunks.extend((text(item["identifier"]), u32(item["mask_bit"]),
                       text(item["permission"]),
                       u8(1 if item["reports_bytes"] else 0)))
    return b"".join(chunks)


def aggregate_work_crc(profile: dict[str, Any], crc_values: Iterable[int]) -> int:
    values = list(crc_values)
    tests = profile["standard"]["tests"]
    if not values or len(values) > len(tests):
        raise ValueError("work CRC requires a non-empty ordered test prefix")
    chunks = []
    for test, actual_crc in zip(tests, values):
        chunks.extend((u16(test["id"]), u32(test["workload_units"]),
                       u32(actual_crc)))
    return crc32_ieee(chunks)


def domain_test_layout(profile: dict[str, Any], symbol: str) -> tuple[int, int]:
    indexes = [index for index, test in enumerate(profile["standard"]["tests"])
               if test["domain"] == symbol]
    if indexes != list(range(indexes[0], indexes[0] + len(indexes))):
        raise ValueError(f"tests for domain {symbol} are not contiguous")
    return indexes[0], len(indexes)


def test_workload_units(profile: dict[str, Any], symbol: str) -> int:
    matches = [test for test in profile["standard"]["tests"]
               if test["symbol"] == symbol]
    if len(matches) != 1:
        raise ValueError(f"exactly one test expected for {symbol}")
    return integer(matches[0]["workload_units"])


def c_hex(value: Any, width: int = 8) -> str:
    return f"0x{integer(value):0{width}X}u"


def header_text(profile: dict[str, Any], profile_crc: int, extended_crc: int) -> str:
    standard = profile["standard"]
    hardware = standard["hardware"]
    workloads = profile["workloads"]
    scoring = profile["scoring"]
    blob_bytes = workloads["storage"]["blob_bytes"]
    return WIPHONE_LICENSE + f"""// Generated by tools/system_benchmark/generate_profile.py. Do not edit.
#pragma once

#include \"SystemBenchmarkTypes.h\"

struct SystemBenchmarkHardwareRequirements {{
  uint16_t cpuMHz;
  uint8_t coreCount;
  bool psramRequired;
  uint16_t frameWidth;
  uint16_t frameHeight;
  uint32_t frameBytes;
  uint32_t flashHz;
  uint8_t flashMode;
  uint32_t tftSpiHz;
}};

struct SystemBenchmarkDomainDescriptor {{
  SystemBenchmarkDomainId id;
  const char* name;
  uint8_t firstTestIndex;
  uint8_t testCount;
}};

struct SystemBenchmarkTestDescriptor {{
  SystemBenchmarkTestId id;
  SystemBenchmarkDomainId domainId;
  const char* name;
  const char* unit;
  const char* outputContract;
  uint32_t workloadUnits;
  SystemBenchmarkOracleClass oracleClass;
  SystemBenchmarkGoldenState goldenState;
  uint32_t expectedCrc;
  uint32_t referenceTimeUs;
}};

struct SystemBenchmarkProfileDescriptor {{
  const char* id;
  uint32_t crc;
  SystemBenchmarkProfileFreezeState freezeState;
  uint8_t warmupCount;
  uint8_t repetitionCount;
  const char* serializationContract;
  const char* workCrcContract;
  SystemBenchmarkHardwareRequirements hardware;
  const uint32_t* supportedHardwareCrcs;
  uint8_t supportedHardwareCrcCount;
}};

struct SystemBenchmarkExtendedDiagnosticDescriptor {{
  const char* identifier;
  uint32_t maskBit;
  const char* permission;
  bool reportsBytes;
}};

struct SystemBenchmarkExtendedProfileDescriptor {{
  const char* id;
  const char* standardCoreId;
  uint32_t crc;
  const SystemBenchmarkExtendedDiagnosticDescriptor* diagnostics;
  uint8_t diagnosticCount;
}};

struct SystemBenchmarkGeomeanUnitVector {{
  uint32_t values[SYSTEM_BENCHMARK_MAX_DOMAIN_TESTS];
  uint8_t count;
  uint32_t expected;
}};

struct SystemBenchmarkScoringDescriptor {{
  const char* individualAlgorithm;
  const char* geomeanAlgorithm;
  const char* domainWeighting;
  const char* globalWeighting;
  uint32_t scoreScale;
  uint32_t maxScore;
}};

static const uint32_t SYSTEM_BENCHMARK_STANDARD_PROFILE_CRC = {c_hex(profile_crc)};
static const uint32_t SYSTEM_BENCHMARK_EXTENDED_PROFILE_CRC = {c_hex(extended_crc)};
static const uint32_t SYSTEM_BENCHMARK_INT_SEED = {c_hex(workloads['int_mix']['seed'])};
static const uint32_t SYSTEM_BENCHMARK_INT_MULTIPLIER = {c_hex(workloads['int_mix']['multiplier'])};
static const uint32_t SYSTEM_BENCHMARK_INT_INCREMENT = {c_hex(workloads['int_mix']['increment'])};
static const uint32_t SYSTEM_BENCHMARK_DUAL_CORE0_SEED = {c_hex(workloads['dual_int_mix']['core0_seed'])};
static const uint32_t SYSTEM_BENCHMARK_DUAL_CORE1_SEED = {c_hex(workloads['dual_int_mix']['core1_seed'])};
static const uint32_t SYSTEM_BENCHMARK_Q16_SEED = {c_hex(workloads['q16_fir']['seed'])};
static const uint32_t SYSTEM_BENCHMARK_FLOAT_SEED = {c_hex(workloads['float_poly']['seed'])};
static const uint32_t SYSTEM_BENCHMARK_DOUBLE_SEED = {c_hex(workloads['double_poly']['seed'])};
static const uint32_t SYSTEM_BENCHMARK_MEMORY_SEED = {c_hex(workloads['memory']['seed'])};
static const uint32_t SYSTEM_BENCHMARK_PCM_SEED = {c_hex(workloads['codec']['pcm_seed'])};
static const uint32_t SYSTEM_BENCHMARK_G722_RATE = {workloads['codec']['g722_rate']}u;
static const uint32_t SYSTEM_BENCHMARK_G722_OPTIONS = {workloads['codec']['g722_options']}u;
static const uint32_t SYSTEM_BENCHMARK_INT_ITERATIONS = {test_workload_units(profile, 'CPU_INT_MIX')}u;
static const uint32_t SYSTEM_BENCHMARK_Q16_OUTPUT_SAMPLES = {test_workload_units(profile, 'CPU_Q16_FIR')}u;
static const uint32_t SYSTEM_BENCHMARK_FLOAT_INPUTS = {test_workload_units(profile, 'CPU_FLOAT_POLY')}u;
static const uint32_t SYSTEM_BENCHMARK_DOUBLE_INPUTS = {test_workload_units(profile, 'CPU_DOUBLE_POLY')}u;
static const uint32_t SYSTEM_BENCHMARK_DUAL_ITERATIONS_PER_CORE = {workloads['dual_int_mix']['iterations_per_core']}u;
static const char SYSTEM_BENCHMARK_MEMORY_TRAFFIC_CONTRACT[] = "{workloads['memory']['traffic_contract']}";
static const size_t SYSTEM_BENCHMARK_INTERNAL_BUFFER_BYTES = {workloads['memory']['internal_buffer_bytes']}u;
static const size_t SYSTEM_BENCHMARK_PSRAM_BUFFER_BYTES = {workloads['memory']['psram_buffer_bytes']}u;
static const size_t SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES = {workloads['memory']['chunk_bytes']}u;
static const size_t SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES = {workloads['codec']['pcm_samples']}u;
static const size_t SYSTEM_BENCHMARK_G711_BYTES = SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES;
static const size_t SYSTEM_BENCHMARK_G722_MAX_BYTES = SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES / 2u;
static const uint8_t SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT = {workloads['graphics']['scene_count']}u;
static const uint8_t SYSTEM_BENCHMARK_GRAPHICS_PRIMITIVE_COUNT = {workloads['graphics']['primitive_count']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_X_MODULUS = {workloads['graphics']['x_modulus']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_X_BIAS = {workloads['graphics']['x_bias']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_Y_MODULUS = {workloads['graphics']['y_modulus']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_Y_BIAS = {workloads['graphics']['y_bias']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_MIN = {workloads['graphics']['rectangle_min']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_SPAN = {workloads['graphics']['rectangle_span']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_MIN = {workloads['graphics']['circle_min']}u;
static const uint16_t SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_SPAN = {workloads['graphics']['circle_span']}u;
static const char SYSTEM_BENCHMARK_GRAPHICS_LABEL[] = "{workloads['graphics']['label_ascii']}";
static const char SYSTEM_BENCHMARK_GRAPHICS_RENDER_CONTRACT[] = "{workloads['graphics']['render_contract']}";
static const char SYSTEM_BENCHMARK_STORAGE_MAPPING_CONTRACT[] = "{workloads['storage']['mapping_contract']}";
static const uint16_t SYSTEM_BENCHMARK_FRAME_WIDTH = {hardware['frame_width']}u;
static const uint16_t SYSTEM_BENCHMARK_FRAME_HEIGHT = {hardware['frame_height']}u;
static const uint32_t SYSTEM_BENCHMARK_FRAME_BYTES = {hardware['frame_bytes']}u;
static const size_t SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES = {blob_bytes}u;
static const uint32_t SYSTEM_BENCHMARK_STORAGE_READ_REPETITIONS = {workloads['storage']['read_repetitions']}u;
static const size_t SYSTEM_BENCHMARK_STORAGE_CHUNK_BYTES = {workloads['storage']['read_chunk_bytes']}u;
static const uint32_t SYSTEM_BENCHMARK_STORAGE_LOGICAL_BYTES = {blob_bytes * workloads['storage']['read_repetitions']}u;
static const uint32_t SYSTEM_BENCHMARK_SCORE_SCALE = {scoring['score_scale']}u;
static const uint32_t SYSTEM_BENCHMARK_MAX_SCORE = {scoring['max_score']}u;
static const uint8_t SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS = 24u;
static const uint8_t SYSTEM_BENCHMARK_GEOMEAN_VECTOR_COUNT = {len(scoring['geomean_unit_vectors'])}u;

extern const SystemBenchmarkProfileDescriptor SYSTEM_BENCHMARK_STANDARD_PROFILE;
extern const SystemBenchmarkExtendedProfileDescriptor SYSTEM_BENCHMARK_EXTENDED_PROFILE;
extern const SystemBenchmarkScoringDescriptor SYSTEM_BENCHMARK_SCORING;
extern const SystemBenchmarkDomainDescriptor SYSTEM_BENCHMARK_DOMAINS[SYSTEM_BENCHMARK_DOMAIN_COUNT];
extern const SystemBenchmarkTestDescriptor SYSTEM_BENCHMARK_TESTS[SYSTEM_BENCHMARK_TEST_COUNT];
extern const int32_t SYSTEM_BENCHMARK_Q16_COEFFICIENTS[16];
extern const uint32_t SYSTEM_BENCHMARK_FLOAT_COEFFICIENT_BITS[8];
extern const uint64_t SYSTEM_BENCHMARK_DOUBLE_COEFFICIENT_BITS[8];
extern const uint32_t SYSTEM_BENCHMARK_GRAPHICS_SCENE_SEEDS[SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT];
extern const uint32_t SYSTEM_BENCHMARK_EXP2_FRACTION_Q31[SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS];
extern const SystemBenchmarkGeomeanUnitVector SYSTEM_BENCHMARK_GEOMEAN_UNIT_VECTORS[SYSTEM_BENCHMARK_GEOMEAN_VECTOR_COUNT];
extern const uint8_t SYSTEM_BENCHMARK_STORAGE_BLOB[SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES + 1u];

const SystemBenchmarkTestDescriptor* systemBenchmarkFindTest(SystemBenchmarkTestId id);
bool systemBenchmarkProfileAllowsOfficialPass();
uint32_t systemBenchmarkCalculateStandardProfileCrc();
uint32_t systemBenchmarkCalculateExtendedProfileCrc();
"""


def byte_literal_lines(blob: bytes) -> str:
    lines = []
    for offset in range(0, len(blob), 32):
        chunk = blob[offset:offset + 32]
        lines.append('  "' + "".join(f"\\x{value:02X}" for value in chunk) + '"')
    return "\n".join(lines)


def source_text(profile: dict[str, Any], blob: bytes, profile_crc: int,
                extended_crc: int) -> str:
    standard = profile["standard"]
    hardware = standard["hardware"]
    workloads = profile["workloads"]
    scoring = profile["scoring"]
    domain_map = {item["symbol"]: item for item in standard["domains"]}
    freeze_symbol = ("SYSTEM_BENCHMARK_PROFILE_FROZEN" if standard["freeze_state"] == "FROZEN"
                     else "SYSTEM_BENCHMARK_PROFILE_PRECALIBRATION")
    domain_lines = []
    for domain in standard["domains"]:
        first, count = domain_test_layout(profile, domain["symbol"])
        domain_lines.append(
            f'  {{ SYSTEM_BENCHMARK_DOMAIN_{domain["symbol"]}, "{domain["name"]}", {first}u, {count}u }},')
    test_lines = []
    for test in standard["tests"]:
        golden = ("SYSTEM_BENCHMARK_GOLDEN_FROZEN" if test["golden_state"] == "FROZEN"
                  else "SYSTEM_BENCHMARK_GOLDEN_PRECALIBRATION")
        oracle = f'SYSTEM_BENCHMARK_ORACLE_{test["oracle"]}'
        crc = 0 if test["expected_crc32"] is None else integer(test["expected_crc32"])
        reference = 0 if test["reference_time_us"] is None else integer(test["reference_time_us"])
        test_lines.append(
            f'  {{ SYSTEM_BENCHMARK_TEST_{test["symbol"]}, SYSTEM_BENCHMARK_DOMAIN_{test["domain"]}, '
            f'"{test["name"]}", "{test["unit"]}", "{test["output_contract"]}", '
            f'{test["workload_units"]}u, {oracle}, {golden}, '
            f'{c_hex(crc)}, {reference}u }},')
    diagnostics = profile["extended"]["diagnostics"]
    diagnostic_lines = "\n".join(
        f'  {{ "{item["identifier"]}", {item["mask_bit"]}u, '
        f'"{item["permission"]}", '
        f'{"true" if item["reports_bytes"] else "false"} }},'
        for item in diagnostics
    )
    q16_values = ", ".join(str(integer(value)) for value in workloads["q16_fir"]["coefficients_q16"])
    float_values = ", ".join(c_hex(value) for value in workloads["float_poly"]["coefficient_bits"])
    double_values = ", ".join(c_hex(value, 16).replace("u", "ULL") for value in workloads["double_poly"]["coefficient_bits"])
    scene_values = ", ".join(c_hex(value) for value in workloads["graphics"]["scene_seeds"])
    exp_values = ", ".join(c_hex(value) for value in scoring["exp2_fraction_q31"])
    hardware_crcs = hardware.get("supported_hardware_crc32", [])
    if hardware_crcs:
        hardware_crc_definition = (
            "static const uint32_t SYSTEM_BENCHMARK_SUPPORTED_HARDWARE_CRCS[] = { "
            + ", ".join(c_hex(value) for value in hardware_crcs) + " };"
        )
        hardware_crc_pointer = "SYSTEM_BENCHMARK_SUPPORTED_HARDWARE_CRCS"
    else:
        hardware_crc_definition = ""
        hardware_crc_pointer = "NULL"
    vector_lines = []
    for vector in scoring["geomean_unit_vectors"]:
        values = list(vector["values"]) + [0] * (6 - len(vector["values"]))
        vector_lines.append(
            "  { { " + ", ".join(f"{value}u" for value in values) +
            f" }}, {len(vector['values'])}u, {vector['expected']}u }},")
    return WIPHONE_LICENSE + f"""// Generated by tools/system_benchmark/generate_profile.py. Do not edit.
#include \"SystemBenchmarkProfile.h\"

#include \"SystemBenchmarkKernels.h\"

#if defined(ARDUINO)
#include <Arduino.h>
#else
#define PROGMEM
#endif

const SystemBenchmarkDomainDescriptor SYSTEM_BENCHMARK_DOMAINS[SYSTEM_BENCHMARK_DOMAIN_COUNT] = {{
{chr(10).join(domain_lines)}
}};

const SystemBenchmarkTestDescriptor SYSTEM_BENCHMARK_TESTS[SYSTEM_BENCHMARK_TEST_COUNT] = {{
{chr(10).join(test_lines)}
}};

{hardware_crc_definition}

const SystemBenchmarkProfileDescriptor SYSTEM_BENCHMARK_STANDARD_PROFILE = {{
  "{standard['id']}",
  {c_hex(profile_crc)},
  {freeze_symbol},
  {standard['warmups']}u,
  {standard['repetitions']}u,
  "{standard['serialization_contract']}",
  "{standard['work_crc_contract']}",
  {{ {hardware['cpu_mhz']}u, {hardware['core_count']}u, {'true' if hardware['psram_required'] else 'false'},
     {hardware['frame_width']}u, {hardware['frame_height']}u, {hardware['frame_bytes']}u,
     {hardware['flash_hz']}u, {flash_mode_code(hardware['flash_mode'])}u, {hardware['tft_spi_hz']}u }},
  {hardware_crc_pointer},
  {len(hardware_crcs)}u
}};

static const SystemBenchmarkExtendedDiagnosticDescriptor SYSTEM_BENCHMARK_EXTENDED_DIAGNOSTICS[] = {{
{diagnostic_lines}
}};

const SystemBenchmarkExtendedProfileDescriptor SYSTEM_BENCHMARK_EXTENDED_PROFILE = {{
  "{profile['extended']['id']}",
  "{profile['extended']['standard_core_id']}",
  {c_hex(extended_crc)},
  SYSTEM_BENCHMARK_EXTENDED_DIAGNOSTICS,
  {len(diagnostics)}u
}};

const SystemBenchmarkScoringDescriptor SYSTEM_BENCHMARK_SCORING = {{
  "{scoring['individual_algorithm']}",
  "{scoring['algorithm']}",
  "{scoring['domain_weighting']}",
  "{scoring['global_weighting']}",
  {scoring['score_scale']}u,
  {scoring['max_score']}u
}};

const int32_t SYSTEM_BENCHMARK_Q16_COEFFICIENTS[16] = {{ {q16_values} }};
const uint32_t SYSTEM_BENCHMARK_FLOAT_COEFFICIENT_BITS[8] = {{ {float_values} }};
const uint64_t SYSTEM_BENCHMARK_DOUBLE_COEFFICIENT_BITS[8] = {{ {double_values} }};
const uint32_t SYSTEM_BENCHMARK_GRAPHICS_SCENE_SEEDS[SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT] = {{ {scene_values} }};
const uint32_t SYSTEM_BENCHMARK_EXP2_FRACTION_Q31[SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS] = {{ {exp_values} }};
const SystemBenchmarkGeomeanUnitVector SYSTEM_BENCHMARK_GEOMEAN_UNIT_VECTORS[SYSTEM_BENCHMARK_GEOMEAN_VECTOR_COUNT] = {{
{chr(10).join(vector_lines)}
}};

const uint8_t SYSTEM_BENCHMARK_STORAGE_BLOB[SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES + 1u] PROGMEM =
{byte_literal_lines(blob)};

static void addText(SystemBenchmarkCrc32& crc, const char* value) {{
  uint16_t length = 0;
  while (value[length] != '\\0') {{
    ++length;
  }}
  crc.addU16(length);
  crc.addBytes(value, length);
}}

uint32_t systemBenchmarkCalculateStandardProfileCrc() {{
  SystemBenchmarkCrc32 crc;
  crc.addBytes("SBP1", 4u);
  addText(crc, SYSTEM_BENCHMARK_STANDARD_PROFILE.id);
  crc.addU8(static_cast<uint8_t>(SYSTEM_BENCHMARK_STANDARD_PROFILE.freezeState));
  crc.addU8(SYSTEM_BENCHMARK_STANDARD_PROFILE.warmupCount);
  crc.addU8(SYSTEM_BENCHMARK_STANDARD_PROFILE.repetitionCount);
  addText(crc, SYSTEM_BENCHMARK_STANDARD_PROFILE.serializationContract);
  addText(crc, SYSTEM_BENCHMARK_STANDARD_PROFILE.workCrcContract);
  const SystemBenchmarkHardwareRequirements& hardware = SYSTEM_BENCHMARK_STANDARD_PROFILE.hardware;
  crc.addU16(hardware.cpuMHz);
  crc.addU8(hardware.coreCount);
  crc.addU8(hardware.psramRequired ? 1u : 0u);
  crc.addU16(hardware.frameWidth);
  crc.addU16(hardware.frameHeight);
  addText(crc, "{hardware['pixel_format']}");
  crc.addU32(hardware.frameBytes);
  crc.addU32(hardware.flashHz);
  crc.addU8(hardware.flashMode);
  crc.addU32(hardware.tftSpiHz);
  crc.addU8(SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcCount);
  for (uint8_t index = 0;
       index < SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcCount;
       ++index) {{
    crc.addU32(SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcs[index]);
  }}
  crc.addU8(SYSTEM_BENCHMARK_DOMAIN_COUNT);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_DOMAIN_COUNT; ++index) {{
    crc.addU8(static_cast<uint8_t>(SYSTEM_BENCHMARK_DOMAINS[index].id));
    addText(crc, SYSTEM_BENCHMARK_DOMAINS[index].name);
    crc.addU8(SYSTEM_BENCHMARK_DOMAINS[index].firstTestIndex);
    crc.addU8(SYSTEM_BENCHMARK_DOMAINS[index].testCount);
  }}
  crc.addU8(SYSTEM_BENCHMARK_TEST_COUNT);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {{
    const SystemBenchmarkTestDescriptor& test = SYSTEM_BENCHMARK_TESTS[index];
    crc.addU16(static_cast<uint16_t>(test.id));
    crc.addU8(static_cast<uint8_t>(test.domainId));
    addText(crc, test.name);
    addText(crc, test.unit);
    addText(crc, test.outputContract);
    crc.addU32(test.workloadUnits);
    crc.addU8(static_cast<uint8_t>(test.oracleClass));
    crc.addU8(static_cast<uint8_t>(test.goldenState));
    crc.addU32(test.expectedCrc);
    crc.addU32(test.referenceTimeUs);
  }}
  crc.addU32({c_hex(workloads['int_mix']['seed'])});
  crc.addU32({c_hex(workloads['int_mix']['multiplier'])});
  crc.addU32({c_hex(workloads['int_mix']['increment'])});
  crc.addU32({c_hex(workloads['dual_int_mix']['core0_seed'])});
  crc.addU32({c_hex(workloads['dual_int_mix']['core1_seed'])});
  crc.addU32(SYSTEM_BENCHMARK_DUAL_ITERATIONS_PER_CORE);
  crc.addU32({c_hex(workloads['q16_fir']['seed'])});
  crc.addU8(16u);
  for (uint8_t index = 0; index < 16u; ++index) {{
    crc.addI32(SYSTEM_BENCHMARK_Q16_COEFFICIENTS[index]);
  }}
  crc.addU32({c_hex(workloads['float_poly']['seed'])});
  for (uint8_t index = 0; index < 8u; ++index) {{
    crc.addU32(SYSTEM_BENCHMARK_FLOAT_COEFFICIENT_BITS[index]);
  }}
  crc.addU32({c_hex(workloads['double_poly']['seed'])});
  for (uint8_t index = 0; index < 8u; ++index) {{
    crc.addU64(SYSTEM_BENCHMARK_DOUBLE_COEFFICIENT_BITS[index]);
  }}
  crc.addU32(SYSTEM_BENCHMARK_INTERNAL_BUFFER_BYTES);
  crc.addU32(SYSTEM_BENCHMARK_PSRAM_BUFFER_BYTES);
  addText(crc, SYSTEM_BENCHMARK_MEMORY_TRAFFIC_CONTRACT);
  crc.addU32(SYSTEM_BENCHMARK_MEMORY_CHUNK_BYTES);
  crc.addU32({c_hex(workloads['memory']['seed'])});
  crc.addU32(SYSTEM_BENCHMARK_CODEC_PCM_SAMPLES);
  crc.addU32({c_hex(workloads['codec']['pcm_seed'])});
  crc.addU32({workloads['codec']['g722_rate']}u);
  crc.addU32({workloads['codec']['g722_options']}u);
  crc.addU8(SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT);
  crc.addU8(SYSTEM_BENCHMARK_GRAPHICS_PRIMITIVE_COUNT);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_X_MODULUS);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_X_BIAS);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_Y_MODULUS);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_Y_BIAS);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_MIN);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_RECTANGLE_SPAN);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_MIN);
  crc.addU16(SYSTEM_BENCHMARK_GRAPHICS_CIRCLE_SPAN);
  addText(crc, SYSTEM_BENCHMARK_GRAPHICS_LABEL);
  addText(crc, SYSTEM_BENCHMARK_GRAPHICS_RENDER_CONTRACT);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_GRAPHICS_SCENE_COUNT; ++index) {{
    crc.addU32(SYSTEM_BENCHMARK_GRAPHICS_SCENE_SEEDS[index]);
  }}
  crc.addU32(SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES);
  crc.addU32(SYSTEM_BENCHMARK_STORAGE_READ_REPETITIONS);
  crc.addU32(SYSTEM_BENCHMARK_STORAGE_CHUNK_BYTES);
  crc.addU32({c_hex(workloads['storage']['seed'])});
  addText(crc, "{workloads['storage']['magic_ascii']}");
  addText(crc, SYSTEM_BENCHMARK_STORAGE_MAPPING_CONTRACT);
  crc.addBytes(SYSTEM_BENCHMARK_STORAGE_BLOB, SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES);
  addText(crc, SYSTEM_BENCHMARK_SCORING.individualAlgorithm);
  addText(crc, SYSTEM_BENCHMARK_SCORING.geomeanAlgorithm);
  addText(crc, SYSTEM_BENCHMARK_SCORING.domainWeighting);
  addText(crc, SYSTEM_BENCHMARK_SCORING.globalWeighting);
  crc.addU32(SYSTEM_BENCHMARK_SCORING.scoreScale);
  crc.addU32(SYSTEM_BENCHMARK_SCORING.maxScore);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_GEOMEAN_FRACTION_BITS; ++index) {{
    crc.addU32(SYSTEM_BENCHMARK_EXP2_FRACTION_Q31[index]);
  }}
  crc.addU8(SYSTEM_BENCHMARK_GEOMEAN_VECTOR_COUNT);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_GEOMEAN_VECTOR_COUNT; ++index) {{
    const SystemBenchmarkGeomeanUnitVector& vector = SYSTEM_BENCHMARK_GEOMEAN_UNIT_VECTORS[index];
    crc.addU8(vector.count);
    for (uint8_t value = 0; value < vector.count; ++value) {{
      crc.addU32(vector.values[value]);
    }}
    crc.addU32(vector.expected);
  }}
  return crc.finish();
}}

uint32_t systemBenchmarkCalculateExtendedProfileCrc() {{
  SystemBenchmarkCrc32 crc;
  crc.addBytes("SBX1", 4u);
  addText(crc, SYSTEM_BENCHMARK_EXTENDED_PROFILE.id);
  addText(crc, SYSTEM_BENCHMARK_EXTENDED_PROFILE.standardCoreId);
  crc.addU8(SYSTEM_BENCHMARK_EXTENDED_PROFILE.diagnosticCount);
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_EXTENDED_PROFILE.diagnosticCount; ++index) {{
    const SystemBenchmarkExtendedDiagnosticDescriptor& diagnostic =
        SYSTEM_BENCHMARK_EXTENDED_PROFILE.diagnostics[index];
    addText(crc, diagnostic.identifier);
    crc.addU32(diagnostic.maskBit);
    addText(crc, diagnostic.permission);
    crc.addU8(diagnostic.reportsBytes ? 1u : 0u);
  }}
  return crc.finish();
}}

const SystemBenchmarkTestDescriptor* systemBenchmarkFindTest(SystemBenchmarkTestId id) {{
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {{
    if (SYSTEM_BENCHMARK_TESTS[index].id == id) {{
      return &SYSTEM_BENCHMARK_TESTS[index];
    }}
  }}
  return NULL;
}}

bool systemBenchmarkProfileAllowsOfficialPass() {{
  if (SYSTEM_BENCHMARK_STANDARD_PROFILE.freezeState != SYSTEM_BENCHMARK_PROFILE_FROZEN ||
      systemBenchmarkCalculateStandardProfileCrc() != SYSTEM_BENCHMARK_STANDARD_PROFILE.crc ||
      SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcs == NULL ||
      SYSTEM_BENCHMARK_STANDARD_PROFILE.supportedHardwareCrcCount == 0u) {{
    return false;
  }}
  for (uint8_t index = 0; index < SYSTEM_BENCHMARK_TEST_COUNT; ++index) {{
    if (SYSTEM_BENCHMARK_TESTS[index].goldenState != SYSTEM_BENCHMARK_GOLDEN_FROZEN ||
        SYSTEM_BENCHMARK_TESTS[index].referenceTimeUs == 0u) {{
      return false;
    }}
  }}
  return true;
}}

static_assert(sizeof(SYSTEM_BENCHMARK_STORAGE_BLOB) == SYSTEM_BENCHMARK_STORAGE_BLOB_BYTES + 1u,
              "storage blob literal must contain exactly one trailing terminator");
"""


def python_mirror_text(profile: dict[str, Any], profile_crc: int,
                       extended_crc: int, blob_crc: int) -> str:
    mirror = copy.deepcopy(profile)
    mirror["generated"] = {
        "standard_profile_crc32": f"0x{profile_crc:08X}",
        "extended_profile_crc32": f"0x{extended_crc:08X}",
        "storage_blob_crc32": f"0x{blob_crc:08X}",
    }
    encoded = json.dumps(mirror, indent=2, sort_keys=True, separators=(",", ": "))
    source = ("# Generated by tools/system_benchmark/generate_profile.py. Do not edit.\n"
              "# Licensed under the WiPhone Public License v1.0.\n"
              "import json as _json\n\n"
              "PROFILE = _json.loads(r'''\n" + encoded + "\n''')\n\n")
    source += '''def _integer(value):
    return int(value, 0) if isinstance(value, str) else value


def _crc32(data):
    state = 0xFFFFFFFF
    for value in data:
        state ^= value
        for _ in range(8):
            state = (state >> 1) ^ (0xEDB88320 if state & 1 else 0)
    return state ^ 0xFFFFFFFF


def _log2_q24(value):
    integer_part = value.bit_length() - 1
    normalized = value << (31 - integer_part)
    fraction = 0
    for bit in range(24):
        normalized = (normalized * normalized) >> 31
        if normalized >= 1 << 32:
            normalized >>= 1
            fraction |= 1 << (23 - bit)
    return (integer_part << 24) | fraction


def _exp2_q24(value):
    integer_part = value >> 24
    fraction = value & ((1 << 24) - 1)
    q31 = 1 << 31
    constants = [_integer(item) for item in PROFILE["scoring"]["exp2_fraction_q31"]]
    for bit, constant in enumerate(constants):
        if fraction & (1 << (23 - bit)):
            q31 = (q31 * constant + (1 << 30)) >> 31
    return ((q31 << integer_part) + (1 << 30)) >> 31


def fixed_geomean(values):
    items = list(values)
    maximum = PROFILE["scoring"]["max_score"]
    if not items or len(items) > 6 or any(
            not isinstance(value, int) or isinstance(value, bool) or
            value <= 0 or value > maximum for value in items):
        raise ValueError("geomean requires one to six positive in-range integers")
    average = (sum(_log2_q24(value) for value in items) + len(items) // 2) // len(items)
    result = _exp2_q24(average)
    if result <= 0 or result > maximum:
        raise ValueError("geomean result is outside the profile range")
    return result


def baseline_delta(current, baseline):
    if not isinstance(current, int) or isinstance(current, bool) or current < 0:
        raise ValueError("current score is out of range")
    if not isinstance(baseline, int) or isinstance(baseline, bool) or baseline <= 0:
        raise ValueError("baseline score is out of range")
    numerator = (current - baseline) * 10000
    if numerator >= 0:
        delta = (numerator + baseline // 2) // baseline
    else:
        delta = -((-numerator + baseline // 2) // baseline)
    return min((1 << 31) - 1, max(-(1 << 31), delta))


def aggregate_work_crc(actual_crcs):
    tests = PROFILE["standard"]["tests"]
    values = list(actual_crcs)
    if len(values) != len(tests):
        raise ValueError("actual CRC list length differs from the profile")
    payload = bytearray()
    missing_seen = False
    present = 0
    for test, value in zip(tests, values):
        if value is None:
            missing_seen = True
            continue
        if missing_seen:
            raise ValueError("actual CRCs must be an ordered prefix")
        if not isinstance(value, str) or len(value) != 8 or value.upper() != value:
            raise ValueError("actual CRC must be eight uppercase hex digits")
        try:
            actual = int(value, 16)
        except ValueError as error:
            raise ValueError("actual CRC is not hexadecimal") from error
        payload.extend(int(test["id"]).to_bytes(2, "little"))
        payload.extend(int(test["workload_units"]).to_bytes(4, "little"))
        payload.extend(actual.to_bytes(4, "little"))
        present += 1
    return None if present == 0 else f"{_crc32(payload):08X}"
'''
    if profile["standard"]["freeze_state"] == "PRECALIBRATION":
        calibration_contract = {
            "standard_profile_id": profile["standard"]["id"],
            "extended_profile_id": profile["extended"]["id"],
            "standard_profile_crc": f"{profile_crc:08X}",
            "extended_profile_crc": f"{extended_crc:08X}",
            "repetitions": profile["standard"]["repetitions"],
            "test_ids": tuple(
                item["name"] for item in profile["standard"]["tests"]
            ),
            "domain_ids": tuple(
                item["symbol"] for item in profile["standard"]["domains"]
            ),
            "diagnostics": tuple(
                copy.deepcopy(profile["extended"]["diagnostics"])
            ),
        }
        source += "\nSYSTEM_BENCHMARK_CALIBRATION_CONTRACT = " + repr(
            calibration_contract
        ) + "\n"
        source += "SYSTEM_BENCHMARK_CALIBRATION_CONTRACT.update({\n"
        source += "    'aggregate_work_crc': aggregate_work_crc,\n"
        source += "})\n"
    if profile["standard"]["freeze_state"] == "FROZEN":
        tests = profile["standard"]["tests"]
        expected_crcs = tuple(f"{integer(item['expected_crc32']):08X}" for item in tests)
        expected_work = aggregate_work_crc(
            profile, (integer(item["expected_crc32"]) for item in tests))
        contract = {
            "standard_profile_id": profile["standard"]["id"],
            "extended_profile_id": profile["extended"]["id"],
            "standard_profile_crc": f"{profile_crc:08X}",
            "extended_profile_crc": f"{extended_crc:08X}",
            "repetitions": profile["standard"]["repetitions"],
            "test_ids": tuple(item["name"] for item in tests),
            "domain_ids": tuple(item["symbol"] for item in profile["standard"]["domains"]),
            "test_domains": tuple(item["domain"] for item in tests),
            "reference_times_us": tuple(integer(item["reference_time_us"]) for item in tests),
            "expected_test_crcs": expected_crcs,
            "expected_work_crc": f"{expected_work:08X}",
            "max_score": profile["scoring"]["max_score"],
            "supported_hardware_crcs": tuple(
                f"{integer(value):08X}" for value in
                profile["standard"]["hardware"]["supported_hardware_crc32"]),
            "diagnostics": tuple(copy.deepcopy(profile["extended"]["diagnostics"])),
            "geomean_unit_vectors": tuple(
                (tuple(item["values"]), item["expected"])
                for item in profile["scoring"]["geomean_unit_vectors"]),
        }
        source += "\nSYSTEM_BENCHMARK_HOST_CONTRACT = " + repr(contract) + "\n"
        source += "SYSTEM_BENCHMARK_HOST_CONTRACT.update({\n"
        source += "    'geomean': fixed_geomean,\n"
        source += "    'baseline_delta': baseline_delta,\n"
        source += "    'aggregate_work_crc': aggregate_work_crc,\n"
        source += "})\n"
    return source


def update_file(path: Path, content: str, check: bool) -> bool:
    if check:
        return path.exists() and path.read_text(encoding="utf-8") == content
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="fail unless every generated file is byte-current")
    args = parser.parse_args()

    profile = json.loads(SOURCE_JSON.read_text(encoding="utf-8"))
    validate(profile)
    blob = storage_blob(profile)
    profile_crc = crc32_ieee((standard_profile_bytes(profile, blob),))
    extended_crc = crc32_ieee((extended_profile_bytes(profile),))
    blob_crc = crc32_ieee((blob,))
    outputs = (
        (HEADER, header_text(profile, profile_crc, extended_crc)),
        (SOURCE, source_text(profile, blob, profile_crc, extended_crc)),
        (PYTHON_MIRROR, python_mirror_text(profile, profile_crc, extended_crc, blob_crc)),
    )
    current = all(update_file(path, content, args.check) for path, content in outputs)
    if args.check and not current:
        print("system benchmark profile artifacts are stale", file=sys.stderr)
        return 1
    print(f"SYSSTD240V1 crc32={profile_crc:08X} storage={blob_crc:08X} "
          f"SYSEXT240V1 crc32={extended_crc:08X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
