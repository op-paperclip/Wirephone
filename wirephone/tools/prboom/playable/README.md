# WiPhone playable PrBoom target

This target is separate from the frozen `WIPHONE_PRBOOM_BENCHMARK` build. It
uses the same pinned Retro-Go PrBoom 2.5.0 engine and read-only raw IWAD VFS,
but it is built with `WIPHONE_PRBOOM_PLAYABLE` and never compiles the benchmark
runtime or deterministic benchmark patch path.

## Runtime contract

- PrBoom owns a dedicated task pinned to ESP32 core 1. Its 32 KiB stack remains
  in internal RAM and is checked continuously through the high-water mark.
- The normal `D_DoomLoop()` and `TryRunTics()` control game simulation at 35 Hz.
  Display backpressure may skip `D_Display()` calls through `I_StartDisplay()`,
  but it never drops or fabricates game tics.
- Audio and networking are disabled in the first playable milestone.
- The private shareware IWAD remains outside the repository and is mounted
  read-only from raw flash at `0x00200000`.

## Video and memory

- PrBoom renders its native Retro-Go `VID_MODE8` framebuffer at 320x240 with
  `screenblocks=7`; playable C/C++ sources are compiled with `-O2`.
- The ST7789 is put in hardware landscape rotation, so the indexed framebuffer
  converts directly to a full-screen 320x240 RGB565 image without scaling or a
  CPU-side transpose.
- Screen 0 is a reserved 76,800-byte internal-RAM buffer. Secondary PrBoom and
  wipe screens are allocated explicitly in PSRAM.
- Presentation copies the completed indexed frame into one 76,800-byte PSRAM
  snapshot. A core-0 worker converts that immutable snapshot directly into two
  4,088-byte internal DMA buffers while VSPI transmits the other buffer. There
  is no full RGB565 PSRAM framebuffer or PSRAM-to-DMA copy pass.
- Per-frame packed low/high palette tables produce two byte-swapped RGB565 pixels
  with one 32-bit DMA-buffer store. Raw SPI therefore sends the controller's
  required big-endian byte order.
- Rendering is gated by an absolute 35 ms visual deadline and DMA ownership. If
  either gate is closed, `I_StartDisplay()` returns false. The engine continues
  simulation and tries to render again later.

## Controls

The picture is upright when the phone is held counter-clockwise with the keypad
on the right. Direction keys are rotated with the picture:

| WiPhone key | Doom action |
| --- | --- |
| Right | Forward / menu up |
| Left | Backward / menu down |
| Up | Turn/menu left |
| Down | Turn/menu right |
| OK | Menu enter |
| Call | Fire |
| End | Use |
| Back | Menu escape/back |
| Select | Run modifier |
| `0` | Strafe modifier |
| `*` | Automap |
| `#` | Pause |
| `1`-`9` | Weapon keys |
| F1 | Toggle FPS/tic overlay |
| F2 | Best-weapon toggle |
| F3 | Use |
| F4 | Automap |

SN7326 state is sampled from `I_StartTic()`. State differences generate paired
PrBoom `ev_keydown` and `ev_keyup` events; an interrupt flag plus bounded fallback
polling prevents release events from being lost.

## Telemetry and acceptance

The optional overlay is generated in the DMA chunks after indexed-color
conversion and therefore does not modify PrBoom's framebuffer or its immutable
snapshot. UART telemetry reports completed visual frames, visual FPS, game-tic
cadence, skipped render attempts, engine render time, indexed snapshot staging
time, worker conversion time, combined LCD pipeline time, stack reserve,
internal heap, and PSRAM. Hardware acceptance requires 18-24 completed frames/s,
a stable picture, working press/release input, approximately 35 game tics/s, no
panic/WDT, and safe app0 plus private-IWAD provisioning only.

The supported local workflow is:

```bash
python3 tools/prboom/build_playable.py \
  --wad /path/to/private/doom1.wad \
  --output /path/outside/repository/prboom-playable
python3 tools/prboom/flash_playable.py \
  --artifacts /path/outside/repository/prboom-playable \
  --wad /path/to/private/doom1.wad
python3 tools/prboom/playable_runner.py \
  --manifest /path/outside/repository/prboom-playable/build-manifest.json \
  --show-logs
```

`flash_playable.py` verifies the canonical source identity, every artifact hash,
profile/layout metadata, app/WAD non-overlap, and the private IWAD size/hash. It
then issues exactly one `write_flash` with the app at `0x00010000` and the IWAD at
`0x00200000`. It has no full-flash or region-erase path and never writes the
bootloader, partition table, NVS, OTA data, app1, or SPIFFS.

The UART runner performs a hard reset, rejects a boot loop, fatal/panic/WDT/heap
markers, and checks multiple five-second telemetry records. Its gates cover
completed visual FPS, 35 Hz game-tic cadence, LCD transfer latency, both task
stack reserves, heap integrity, internal RAM, and PSRAM.
