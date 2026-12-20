# WiPhone UART test harness

`WIPHONE_TEST_HARNESS` is an opt-in build flavor. It is not enabled in
`config.h`. Build it through the identity-aware System Benchmark builder, which
checks generated profile freshness and stages the required build identity header:

```sh
python3 tools/system_benchmark/build.py \
  --flavor harness \
  --output /path/outside/WiPhone/repository
```

Do not invoke `arduino-cli compile` directly: the source tree intentionally does
not contain `SystemBenchmarkBuildIdentity.h`; `build.py` generates it only in the
isolated staging sketch.

The harness uses UART0 through the onboard CP2104 at 500000 baud, 8N1. The host
client has no flash, erase, reset, OTA, reboot, unrestricted diagnostics, or
UART-passthrough commands. The bounded System Benchmark diagnostics described
below are the only opt-in exception. Firmware menu entries, the microphone test,
and legacy Easter egg actions are also disabled in a harness build.

## Host client

The client uses Linux `termios` directly and does not require pyserial:

```sh
tools/harness/wiphone_harness.py ping
tools/harness/wiphone_harness.py info
tools/harness/wiphone_harness.py state
tools/harness/wiphone_harness.py game-state
tools/harness/wiphone_harness.py benchmark
tools/harness/wiphone_harness.py system-benchmark --calibration --profile standard
tools/harness/wiphone_harness.py system-benchmark --calibration --profile extended
tools/harness/wiphone_harness.py game-fps
tools/harness/wiphone_harness.py game-start 2 9 3
tools/harness/wiphone_harness.py app gravity
tools/harness/wiphone_harness.py key tap DOWN
tools/harness/wiphone_harness.py key down LEFT
tools/harness/wiphone_harness.py key up LEFT
tools/harness/wiphone_harness.py sync
tools/harness/wiphone_harness.py screenshot frame.png
```

It opens the unique CP2104 under `/dev/serial/by-id` exclusively. Screenshot
files are created with mode `0600` and are not overwritten unless `--force` is
specified. Non-protocol firmware logs are suppressed unless `--show-logs` is
explicitly requested.

`app gravity` starts only the Gravity Defied test app directly and refuses to
run while the phone is locked. It does not change persisted phone settings.
After a normal unlock, harness builds suppress inactivity screen sleep and
re-locking so long UART captures do not interrupt a test; they never unlock an
already locked phone. `game-start SET TRACK LEAGUE` can load any valid embedded
track and bike league for parity tests without changing unlocks, progress, or
records.

## System Benchmark

Run the official Standard profile with:

```sh
tools/harness/wiphone_harness.py system-benchmark --profile standard
```

A generated `PRECALIBRATION` profile must be requested explicitly and is never
accepted as official, scored, or compared with a compatible baseline:

```sh
tools/harness/wiphone_harness.py system-benchmark --calibration --profile standard
```

The calibration parser still requires exact profile/build identities, a nonzero
hardware CRC, a consistent ordered `(n,med,ac)` completed-work prefix, the
computed aggregate work CRC, bounded durations, and safe cleanup. A successful
full run is reported as `run=CALIBRATION`, `official=0`; an unsafe partial run is
accepted only as diagnostic evidence and exits nonzero. Omitting `--calibration`
continues to require the frozen official host contract.

Extended starts with the unchanged Standard core. Its environmental diagnostics
are opt-in; the host has no arbitrary-mask option. Scratch writes, raw display
DMA, and network traffic require explicit flags:

```sh
tools/harness/wiphone_harness.py system-benchmark --profile extended \
  --storage spiffs --storage sd --allow-dma
tools/harness/wiphone_harness.py system-benchmark --profile extended \
  --allow-network
```

`--storage` is repeatable and permits only the named benchmark scratch target.
`--allow-network` is deliberately separate from storage/DMA authorization. The
client sets a generated network mask bit only when that flag is present; a
response containing an unauthorized network bit is rejected. Standard rejects
all Extended permission flags. Extended with no flags sends the canonical zero
permission mask, so unavailable or unapproved diagnostics report `SKIP` without
performing the operation.

The host writes exactly one `SYSTEM_BENCH_START` command. A successful start has
no acknowledgement, progress polling, per-test lines, screenshots, or further
host writes. A same-sequence intermediate `OK` is an error. The host ignores
foreign sequence traffic and waits for either the matching immediate `ERR` or
one matching final `SYSTEM_BENCH,V1` response. Minimum waits are 180 seconds for
Standard and 300 seconds for Extended; a larger global `--timeout` is preserved.
The final report payload is accepted through byte 893 of the firmware's 896-byte
TX buffer, reserving two bytes for CRLF and one for the terminating NUL. A
894-byte or truncated payload is rejected; firmware formatting overflow is the
short `ERR,REPORT_OVERFLOW`, never a partial valid-looking result.

The strict parser consumes the generated profile mirror rather than embedding
unfrozen goldens or reference times. The generated module must export
`SYSTEM_BENCHMARK_HOST_CONTRACT` with ordered test/domain metadata, profile and
hardware CRCs, reference times, goldens, diagnostic permission bits, and the
canonical fixed-point geomean, baseline-delta, and aggregate-work-CRC helpers.
A `PRECALIBRATION` mirror without that frozen host contract is rejected on the
official path instead of being treated as official. `--calibration` loads the
separate generated `SYSTEM_BENCHMARK_CALIBRATION_CONTRACT`, which intentionally
contains no references, frozen goldens, score helpers, or hardware allowlist.
This separation prevents calibration evidence from entering official acceptance.

The final wire keys are exact and ordered:

```text
@WP1,<seq>,SYSTEM_BENCH,V1,run=...,off=...,safe=...,p=...,pid=...,xid=...,bid=...,fw=...,pc=...,xc=...,hw=...,gold=...,wc=...,ac=...,fail=...,n=...,med=...,ss=...,ds=...,gs=...,bl=...,bg=...,bd=...,xm=...,xd=...,tm=...
```

`n`, `med`, `ss`, `ds`, and the ordered actual-CRC list `ac` use `;` separators.
`fail` is `test_id:expected_crc:actual_crc` or `-`. Extended `xd` entries follow
the generated diagnostic order and use compact `status:bytes:duration_us` values
separated by `;`: `P` = `PASS`, `S` = `SKIP`, `F` = `DIAG_FAIL`, and `U` =
`UNSAFE`. An unselected or unavailable diagnostic is `S:0:0`. The parser
rejects missing, duplicate, unknown, or reordered keys; malformed
IDs/CRCs/lists/numbers; integer overflow; profile/hardware/work incompatibility;
score, geomean, aggregate CRC, or baseline-delta tampering; and invalid
Standard/Extended status combinations.
`safe=0` can never receive official acceptance or use a compatible baseline.
A safe cancellation is reported distinctly as `run=CANCELLED`, retains only the
consistent completed-work prefix, withholds all scores, and exits nonzero. If
cleanup fails, `UNSAFE` takes precedence over `CANCELLED`. Extended cancellation
may retain completed diagnostic evidence only after a complete valid Standard
core.
Stable host output is one `key=value` per line, including every actual test CRC,
median, subtest/domain/global score, baseline state/delta, and Extended result.

### Privacy and transfer completion

Standard reads only the generated immutable blob proven to be inside the running
application partition. It does not read SPIFFS, SD, NVS, OTA metadata, contacts,
messages, account data, credentials, or other mutable user data. Extended
scratch diagnostics expose only generated diagnostic IDs, byte counts, statuses,
and durations. The UART response and stable host report contain no filenames,
file contents, MAC address, SSID, IP address, endpoint, SIP/account value, or
credential. The network diagnostic may use only the target's already configured
numeric endpoint after explicit `--allow-network`; the host neither discovers
nor prints it.

A Standard Display sample ends only after the synchronous full-screen transfer
returns. Extended raw-DMA byte/time metrics count completed physical SPI DMA
transactions, not queued submissions; the board has no TE signal, so this means
SPI completion rather than panel scanout. The single final UART response is sent
only after the last measured transfer and bounded cleanup have completed. Host
commands and screenshots may resume after that final response only when
`safe=1`; `UNSAFE`/`safe=0` is not evidence that GUI, storage, or display-bus
ownership was restored.

## Production gameplay FPS observer

`game-fps` is a passive measurement of the currently running, ordinary
`GravityDefiedApp` ride. Start Gravity through its normal GUI, enter a level,
then run:

```sh
tools/harness/wiphone_harness.py game-fps
```

The command does not start the deterministic benchmark, replace the level,
change input, enter an exclusive loop, pause phone services, or draw a result
screen. The regular main loop continues to service keypad, Wi-Fi, SIP, audio,
battery and scheduled events. The observer waits for one completed full-screen
transfer as its timestamp baseline and then measures exactly 300
completion-to-completion intervals. It reports only after the 300th subsequent
DMA completion. Leaving the ride, pausing, receiving a call, sleeping, exiting,
or losing the production DMA pipeline produces a failed sample instead of
silently shortening the window.

A `PASS` requires 300 rendered frames and 300 completed transfer intervals,
physically plausible LCD timings, and completed-transfer throughput between
22.0 and 22.4 FPS. The rate is
`300 * 1,000,000 / (last_completion_us - first_completion_us)`; queued
submissions are not completions. The firmware emits no per-frame UART traffic.
The on-screen FPS/LCD overlay is independently available in the regular
Gravity Defied `Options` menu and does not need to be enabled for this observer.

The regular firmware also exposes `Benchmark >` in Gravity Defied's own main
menu. That mode runs a transient normal embedded track through the production
`GravityDefiedApp`, keeps the phone main loop active, applies automatic
acceleration, and shows a 300-interval completion result inside the game. It is
available without `WIPHONE_TEST_HARNESS`. It does not modify progress or
highscores. This menu benchmark is convenient device-side evidence, but the
separate `game-fps` observer remains the acceptance path for an ordinary level
that was entered without benchmark mode.

## Deterministic Gravity Defied benchmark

Run the host-side V2 benchmark with:

```sh
tools/harness/wiphone_harness.py benchmark
```

The target must be an unlocked `WIPHONE_TEST_HARNESS` build with the
`GD240X320V3` profile, a 240x320 RGB565 display, the frozen normal GUI clock at
27 MHz, the Gravity-only raw-DMA clock at 40 MHz, and a 240 MHz CPU. Close
serial monitors and every other CP2104 client first. The host retains the
exclusive `TIOCEXCL` UART lock for the whole run.

The host sends exactly one `BENCH_START` command and then sends no more bytes
until the final result arrives. There is no intermediate acknowledgement. Do
not request a screenshot or send keys, commands, diagnostics, or other UART
traffic during the run; concurrent UART output also invalidates wall-time and
LCD-throughput measurements. The benchmark wait is at least 60 seconds even
when the global `--timeout` remains at its 20-second default.

A `PASS` requires the fixed profile and dimensions, an exact 240 MHz CPU,
a frozen 27 MHz normal GUI clock, a 40 MHz Gravity raw-DMA clock, 750 physics
steps, 15000 ms of simulated time, 300 rendered frames, 300 submitted frames,
and 300 completed full-screen transfers, plus finish step 750. The raw `finish`
value and the profile, workload, and frame CRC32 values are frozen. The host
requires profile CRC `B2A2C65D`, workload CRC `0D4BBA34`, and final-frame CRC
`B68BE2E2` for a passing result. It also checks all count/timing relationships,
unsigned integer bounds, a physically plausible LCD transfer minimum, an
actual FPS ceiling of 22.4, and a finite-run acceptance floor of 22.0 FPS.

`GD240X320V3` re-freezes the V2 workload at a 40 MHz raw-DMA clock. The
preceding 80 MHz clock corrupted the ST7789 address state on the reference
panel, producing torn and duplicated scanlines and, in the worst case, a panel
that stayed white while DMA still reported completed transfers. Only the display
clock changed: the workload, goldens, run invariants and FPS band are V2's, and
the frozen workload and frame CRC values are unchanged.

The V3 profile was validated with six deterministic runs: 6/6 `PASS`,
`22.180-22.181` completed transfers/s, 300/300 completed frames per run, exact
frozen profile/work/frame CRC values, finish step 750, and zero late frames.
Mean LCD transfer time was about 42.8 ms and mean render time about 32.6 ms;
the measured LCD minimum was 31.8 ms against a 30.7 ms wire-time floor. The
ordinary production observer passed at 22.220 FPS. This proves the
Gravity-owned display session only; it does not change the 27 MHz clock used by
normal GUI rendering or the frozen System Benchmark V1.

The optimized target uses a bounded one-frame-in-flight pipeline with two full
PSRAM framebuffer allocations. The renderer draws directly into the framebuffer
currently owned by the GUI sprite. Once the previous transfer is complete, the
harness swaps the sprite to the free framebuffer and submits the newly rendered,
now-stable buffer to a worker on the other core. The worker feeds VSPI DMA through
two small internal DMA-capable staging buffers. Rendering may overlap the
previous physical transfer, but there is no full-frame snapshot copy and frames
are never dropped, coalesced, or overwritten in flight. `pushes` and `lcd_n`
advance only when the DMA driver reports completion. The final measured frame
enters an explicit drain phase, and `wall_us` is frozen only after transfer 300
completes. LCD timing covers the full address-window plus pixel DMA operation;
framebuffer swap/queue delay, render, pacing, RTOS interference, and final drain
remain visible in end-to-end `wall_us` rather than being mislabeled as LCD wire
time.

Every partial DMA failure drains all descriptors still owned by the SPI driver
before the worker can report an error. Teardown removes the raw SPI device,
frees VSPI, restores the TFT chip-select as a deselected output, invokes Arduino
`SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, -1)`, and verifies that the Arduino bus
exists. Only then does the worker send its terminal result and stop; the main
task deletes the worker before restoring the sprite's original framebuffer and
freeing the alternate PSRAM allocation. The unmeasured result screen uses the
normal GUI push only after both SPI and framebuffer ownership restoration are
proven. A stop, cleanup, SPI restoration, or framebuffer ownership failure
suppresses that fallback and keeps the harness in its exclusive fault state. It
retries only safe terminal cleanup; ordinary GUI/SD SPI work cannot resume unless
restoration is eventually proven. Otherwise a device reset is required.

Actual FPS is `completed pushes * 1000000 / wall_us`; it is completed full-screen
transfers per measured wall-clock second, not queued submissions or simulated
frames per second. Completion means the SPI DMA transaction stream has returned,
not panel scanout: the board does not expose a TE signal. The target also
compares a read-only raw CRC32 of the SPIFFS partition immediately before and
after the transient benchmark session lifecycle. A read failure or any change
reports `SPIFFS_READ` or `SPIFFS_CHANGED`; the CRC itself and partition contents
are never exposed.

Output is stable, one `key=value` per line. `p_avg`, `r_avg`, `lcd_avg`,
`late_avg`, and `fps` always have three decimal places. A target `FAIL` still
prints its validated partial metrics and makes the client exit with status 1.
After the final response has been emitted, the target leaves the final result
screen visible; UART commands and screenshots may resume only then.

Framebuffer capture reads the full-screen 16-bit GUI sprite as RGB565BE and
validates every 16x16 tile plus the assembled frame with CRC32. Tiles are sent
in bounded 16 KiB bursts; the host timeout is renewed only after a valid new
tile, so it measures stalled progress rather than total frame duration.
Applications which draw directly to the physical LCD cannot be captured because
LCD reads are not functional on the tested hardware. Capturable applications,
including the Gravity Defied port, must render through the GUI full-screen sprite.

## Protocol

Commands are bounded comma-separated lines with exact field counts. Sequence numbers
are unsigned, non-zero 32-bit decimal values. Firmware handles at most one complete
command per main-loop iteration so an injected key is processed and redrawn before a
following framebuffer request:

```text
@WP1,<seq>,PING
@WP1,<seq>,INFO
@WP1,<seq>,STATE
@WP1,<seq>,GAME
@WP1,<seq>,GAME_START,<set>,<track>,<league>
@WP1,<seq>,APP,GRAVITY
@WP1,<seq>,KEY,TAP,<name>
@WP1,<seq>,KEY,KD,<name>
@WP1,<seq>,KEY,KU,<name>
@WP1,<seq>,SYNC
@WP1,<seq>,GAME_FPS_START
@WP1,<seq>,BENCH_START
@WP1,<seq>,SYSTEM_BENCH_START,STANDARD
@WP1,<seq>,SYSTEM_BENCH_START,EXTENDED,<8-uppercase-hex-mask>
@WP1,<seq>,FB_GET,AUTO
```

The passive production-game result has 22 fields:

```text
@WP1,<seq>,GAME_FPS,GRAVITY,V2,<status>,<error>,<intervals>,<frames>,<wall_us>,<r_n>,<r_sum>,<r_min>,<r_max>,<lcd_n>,<lcd_sum>,<lcd_min>,<lcd_max>,<late_n>,<late_sum>,<late_max>,<total_completions>
```

The benchmark has one final positional response (40 comma-separated fields,
indexed 0 through 39 including `@WP1`):

```text
@WP1,<seq>,BENCH,GRAVITY,V2,<status>,<error>,<profile>,<fw>,<w>,<h>,<fmt>,<spi_hz>,<cpu_mhz>,<profile_crc>,<steps>,<sim_ms>,<game_ms>,<frames>,<pushes>,<wall_us>,<finish>,<finish_step>,<work_crc>,<frame_crc>,<p_n>,<p_sum>,<p_min>,<p_max>,<r_n>,<r_sum>,<r_min>,<r_max>,<lcd_n>,<lcd_sum>,<lcd_min>,<lcd_max>,<late_n>,<late_sum>,<late_max>
```

A command-level failure may instead return the usual immediate
`@WP1,<seq>,ERR,<reason>`. It is handled before positional result parsing.

A frame is returned as:

```text
@WP1,<seq>,FB_BEGIN,<frame>,240,320,RGB565BE,<tile-count>
@WP1,<seq>,FB_TILE,<frame>,<index>,<x>,<y>,<w>,<h>,<base64>,<crc32>
@WP1,<seq>,FB_END,<frame>,<frame-crc32>
```
