# Gravity Defied asset embedding

The port keeps the original game resources in flash instead of copying files
into the WiPhone SPIFFS partition. Those resources are the original Gravity
Defied's and belong to Codebrew Software; the port's own code is GPL-2.0.

Regenerate the embedded level archive and indexed RGB565 images from the sibling
`gravity_defied_cpp/assets` directory:

```sh
python3 tools/gravity/embed_asset.py
python3 tools/gravity/embed_images.py
```

`embed_images.py` requires Pillow. It preserves fully transparent pixels as a
palette index and rejects partially transparent or over-256-color input. The
resulting `GravityImages.cpp` contains one byte per pixel plus RGB565 palettes;
no runtime image decoder or heap allocation is required.

## Runtime performance UI

The regular Gravity Defied main menu contains `Benchmark >`. It starts a
transient embedded track through the normal `GravityDefiedApp` and production
ping-pong/DMA display pipeline, keeps the phone main loop active, applies held
acceleration, and reports exactly 300 completed LCD intervals on the result
screen. It does not modify progress or highscores.

`Options > FPS counter` persists an `On`/`Off` value as `fpsCounter` in
`/gravity_config.ini`. The ride overlay is based on completed DMA transfers,
not queued submissions, and displays rolling completed FPS plus the latest LCD
transfer duration. Overlay rendering is included in the measured render cost.

The menu benchmark is distinct from the harness-only UART `BENCH_START`
deterministic profile. Hardware acceptance for an ordinary manually entered
level uses the passive harness `game-fps` observer documented in
`tools/harness/README.md`; it does not enable benchmark mode or replace gameplay
input.
