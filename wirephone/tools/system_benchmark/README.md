# WiPhone System Benchmark profile and kernels

This directory owns the host-side source of truth for the versioned System
Benchmark profiles. The firmware files are under `src/system_benchmark/`.
These files use the WiPhone Public License v1.0; they are not part of the
Gravity Defied GPL port.

## Profile lifecycle

`profile_v1.json` is the only editable profile metadata source.
`generate_profile.py` deterministically generates:

- `src/system_benchmark/SystemBenchmarkProfile.h`;
- `src/system_benchmark/SystemBenchmarkProfile.cpp`;
- `tools/system_benchmark/profile_v1_generated.py`.

Run generation and the focused tests from the repository root:

```sh
python3 tools/system_benchmark/generate_profile.py
python3 tools/system_benchmark/generate_profile.py --check
python3 -m unittest discover -s tools/system_benchmark -p 'test_*.py'
python3 tools/system_benchmark/reference_oracle.py
```

The generator rejects changes to the V1 domain/test/diagnostic order, the
1-warmup/9-repetition contract, inconsistent buffer/traffic sizes, and a
`FROZEN` profile with missing goldens or reference times. Re-running the
generator with unchanged JSON produces byte-identical files.

`SYSSTD240V1` is `FROZEN` with profile CRC `20D84CF1`. Its complete
expected-CRC table, positive reference times, and hardware allowlist entry
`9BE6EE6D` were frozen from 11 safe target calibration runs. The independent
11-run frozen validation series completed with 11/11 official `PASS` results,
stable work CRC `F4D1C7A4`, and global scores from 1000 to 1001.
The V1 hardware fingerprint derives PSRAM identity from the stable 8 MiB chip
capacity reported by `esp_spiram_get_size()` and maps it to the frozen initial
managed-heap value `4193940`. It must not use Arduino-ESP32 1.0.5
`ESP.getPsramSize()`: that getter sums current free and allocated heap bytes and
loses allocator-header bytes when applications split blocks. Hardware
validation confirmed CRC `9BE6EE6D` before and after the Gravity double-buffer
lifecycle without changing the frozen profile or allowlist.
Run the official target path with:

```sh
python3 tools/harness/wiphone_harness.py system-benchmark --profile standard
```

The explicit `--calibration` path remains available only for future generated
`PRECALIBRATION` profiles. It loads only
`SYSTEM_BENCHMARK_CALIBRATION_CONTRACT`; it validates ordered medians/actual
CRCs and aggregate work CRC but cannot issue scores, official acceptance, or
compatible-baseline comparisons.

`reference_oracle.py` computes candidates for integer, Q16.16, bounded memory,
G.711, G.722 through the repository's existing host-buildable C API, and the
immutable storage asset. ESP32 float/double results and renderer/display
results are explicitly `TARGET_ONLY`. Oracle output never edits or freezes the
profile.

## Canonical data contracts

All benchmark CRCs use reflected IEEE CRC32:

- initial state `0xFFFFFFFF`;
- polynomial `0xEDB88320`;
- final complement;
- integers serialized least-significant byte first;
- `float` and `double` serialized from IEEE bit patterns copied with `memcpy`;
- no struct padding, pointer values, allocator state, or timing enters a CRC.

The aggregate work CRC serializes ordered `(uint16 test_id, uint32
workload_units, uint32 actual_crc)` tuples. Profile CRC covers ordered
metadata, hardware requirements, seeds, coefficients, workload constants,
storage bytes, goldens, references, and the integer geomean contract. Extended
profile metadata has its own CRC.

## Firmware kernel boundary

`SystemBenchmarkKernels` is C++11 and uses no dynamic containers. The timed CPU,
memory, and software codec entry points allocate nothing, log nothing, and do
not calculate CRCs. Callers allocate all fixed buffers and run preparation,
state reset, CRC, formatting, and cleanup outside the timed interval.

Required caller-owned capacities are generated constants:

- two 16 KiB internal buffers;
- two 256 KiB PSRAM buffers;
- 65,536 PCM samples, up to 65,536 G.711 bytes, and 65,536 decoded samples;
- caller-owned G.722 encoder/decoder states reset before every timed call.

`systemBenchmarkRunDualIntWorker()` is only a pure worker body. Engine must
create, pin, synchronize, and destroy both FreeRTOS workers before/after timed
runs, then combine core 0 and core 1 outputs in that order.

Graphics, LCD, and raw flash ownership stay outside kernels:

- graphics exposes four ordered scene contracts and an RGB565 little-endian CRC
  helper; Engine/App must implement the frozen `TFT_eSprite` primitive script
  and explicit font/text state before target golden freeze;
- display exposes only the exact 153,600-byte completed-transfer predicate;
  Engine must time a synchronous full-screen push through normal GUI ownership;
- storage exposes the immutable 64 KiB `PROGMEM` blob and a range validator;
  Engine must map its address to a physical flash address, prove the full blob
  lies within the running app partition, perform 16 bounded reads (1 MiB
  logical traffic), and keep raw
  API calls and CRC passes outside the timed kernel.

No UI, raw LCD/DMA ownership, raw flash API, filesystem operation, Audio
hardware route, or FreeRTOS orchestration is implemented here. `build.py` is
also intentionally deferred to the build-identity phase.

## Freeze procedure

1. Keep all generated candidates as `PRECALIBRATION` while comparing the host
   oracle with device CRC output.
2. Resolve only serialization or operation-order defects; obtain float/double,
   graphics, and display CRCs from the exact legacy target build.
3. Record complete expected CRCs in `profile_v1.json`.
4. Measure 11 Standard device runs and record each reference as the median of
   the 11 device medians.
5. Set the profile to `FROZEN`, regenerate, run `--check` and unit tests, then
   repeat target validation against the new profile CRC.

Changing frozen order, workloads, seeds/assets, serialization, goldens,
references, score algorithm, or required clocks requires a new profile CRC;
changing a published V1 contract requires a new profile ID.
