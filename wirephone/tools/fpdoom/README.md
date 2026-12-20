# WiPhone FPDoom headless benchmark

This tree stages a standalone GPL FPDoom/Linux Doom application. It is not part
of the regular WiPhone firmware build.

## Scope

- game logic only: no framebuffer, LCD transfer, audio, input, or networking;
- fixed 3 MiB external-RAM zone;
- built-in shareware `DEMO1` timedemo;
- private IWAD streamed through a read-only raw-flash VFS;
- one final UART report with deterministic state CRC and timing percentiles.

The pinned engine inputs and licenses are documented in [UPSTREAM.md](UPSTREAM.md).
No WAD or demo asset belongs in this directory.

## Frozen host profile

`profile.json` freezes canonical state CRC format 2 for the pinned engine and
private Doom shareware 1.9 fixture. Three independent host runs completed
`DEMO1` in exactly 5026 gametics with state CRC `D8D332C8` and the 3 MiB zone.
The ESP32 acceptance contract requires the target result to match that CRC and
pass the 35 game-tics/s performance gate.

## Hardware acceptance

The standalone build `D1-677D74FD63E85C2B` completed the same 5026-gametic
`DEMO1` on the WiPhone at 329.687 game tics/s. State CRC was `D8D332C8`, all
5026 timing samples were accounted for, heap integrity passed, and 61,916 bytes
of the 64 KiB task stack remained. Video, audio, and networking stayed disabled.
After the run, the complete regular app0 image was restored and its 0x640000-byte
readback matched the prepared recovery image byte-for-byte by SHA-256.

## Flash layout

The standalone image is written only at `app0 @ 0x00010000`. Its binary must end
at or before `0x00200000`. The private 4,196,020-byte IWAD starts at
`0x00200000` and ends at `0x006006B4`, entirely within app0. Build tooling must
reject overlap before any write.

Provisioning uses one `write_flash` operation for the app and IWAD and no
separate erase operation. Restoration writes a regular firmware image padded
with `0xFF` through the complete 0x640000-byte app0 range, removing the private
fixture tail. Bootloader, partition table, NVS, OTA metadata, app1, and SPIFFS
are outside this benchmark's write scope.

## Engine staging

```bash
python3 tools/fpdoom/prepare_engine.py /path/outside/repository/engine
python3 -m unittest discover -s tools/fpdoom/tests -v
```

`prepare_engine.py` verifies the pinned source-tree and patch checksums, applies
the upstream FPDoom patch plus the WiPhone headless, runtime, canonical-state,
and ESP32-memory patches, rejects asset suffixes, and emits a provenance record.
It refuses an existing destination.
