# Retro-Go PrBoom 2.5.0 standalone benchmark

This directory builds the exact Retro-Go PrBoom component used by the WiPhone
benchmark. The vendor snapshot is never edited in place: `prepare_engine.py`
verifies it, copies it to a temporary staging tree, and applies the checksummed
queue in `patches/series.json`.

## Upstream pin and filtered import

- Repository: `https://github.com/ducalex/retro-go.git`
- Retro-Go commit: `4ced120669750ca7228fd0414211430c1d923166`
- Commit root tree: `d946cdbb87b356bd4cb459b3a10c058f359cf998`
- Component: `prboom-go/components/prboom`
- Upstream component tree: `374d0890cb2e9ea2fe804316ba5c4d08066e351c`
- Local filtered vendor tree: `b38aba8ea2121a0d8b3eeb1d37dde354f2ee4e68`
- Local 159-file manifest SHA-256:
  `6569fdb2a744a6e7ce414a183d0e58bd7e30ddfe108d8576f914ed33aa2774eb`
- Relevant 156-file source/resource manifest SHA-256:
  `a9c0d09c70a2404d385bbe41e2bf017d299f483ed1f5627441fd5659c32f73de`

The upstream component contains `data/doom1.wad`. It is deliberately excluded
from the in-tree import. All other 159 files are byte-identical to the pinned
component and keep Git mode `100644`. The bundled GPL `data/prboom.wad` remains
part of the source component and is pinned separately by `prepare_engine.py`.
`vendor-source.sha256` gives reviewable per-file hashes for the build surface.

## Reproducible host build and run

Run from the WiPhone repository root. The output must be outside the repository;
the IWAD remains an external fixture and is never copied into the output. Set
`WIPHONE_DOOM_IWAD` to your own copy of the IWAD first — it is not distributed
with this repository.

```sh
python3 tools/prboom/build_host.py \
  --output /tmp/wiphone-prboom-host \
  --wad "$WIPHONE_DOOM_IWAD" \
  --runs 3
```

Build without executing the fixture:

```sh
python3 tools/prboom/build_host.py --output /tmp/wiphone-prboom-host
```

Address/undefined sanitizer build and run:

```sh
python3 tools/prboom/build_host.py \
  --output /tmp/wiphone-prboom-sanitized \
  --wad "$WIPHONE_DOOM_IWAD" \
  --runs 1 --sanitizers
```

Tests:

```sh
python3 -m unittest discover -s tools/prboom/tests -v
```

The host and ESP32 targets run real `D_DoomMain -> G_Ticker -> P_Ticker`.
`W_Init`, `R_InitData`, and `P_Init`/`R_InitSprites` remain intact.
`-nodraw -noblit -nosound` and platform stubs prevent framebuffer, video,
audio, and network I/O. The shared `shared/d_bench*.{c,h}` files define the
exact demo lifecycle, timing, checkpoints, and PrBoom-specific canonical state
CRC on both targets.

Frozen DEMO1 contract: 5026 game tics, 5026 commands, 5026 completed
`G_Ticker` and `P_Ticker` calls, 5026 samples, and one terminal marker. State
format `retro-go-prboom-2.5.0-canonical-v3` has final CRC `45D222B5` and frozen
checkpoints `1:284705B3`, `93:D0608AA8`, `1000:9EE4D040`,
`2500:450EC051`, `4000:5CF5EE39`, and `5026:45D222B5`.

## Standalone ESP32 build

The target requires Arduino CLI 1.5.1 and Arduino-ESP32 1.0.5 in the
`wi-phone` distrobox. Staging and build directories must stay under `/dev/shm`;
the artifact directory must be outside the repository. The external shareware
IWAD is verified by size and SHA-256 but is never copied into staging or
artifacts.

```sh
python3 tools/prboom/build_target.py \
  --output /tmp/wiphone-prboom-target \
  --wad "$WIPHONE_DOOM_IWAD" \
  --container wi-phone \
  --temp-root /dev/shm/prboom-target
```

The build freezes the WROVER FQBN and custom `partitions.csv`, limits the app
image to `[0x10000, 0x200000]`, and publishes the BIN, ELF, linker map,
partition image, partition CSV, hashes, section sizes, and layout margin. The
raw IWAD belongs at `0x200000`; this command does not flash it or the app.

The runtime uses a dynamic 64 KiB internal-RAM task stack pinned to core 1 at
priority 2. Timing storage, zone/cache/level allocations, WAD lump metadata,
and mutable `states`/`mobjinfo` copies use explicit PSRAM-capability allocators.
UART is 500000 baud. `hardware_runner.py` validates the strict `PRBOOM_*` UART
contract after an independently authorized flash; it is not part of the build
and does not flash anything itself.
