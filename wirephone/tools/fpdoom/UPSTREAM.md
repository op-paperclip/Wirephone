# FPDoom source provenance

This directory contains source inputs for an isolated GPL-licensed Doom benchmark.
It is deliberately outside the regular WiPhone firmware compiler roots.

## id Software Doom

- Repository: `https://github.com/id-Software/DOOM`
- Commit: `a77dfb96cb91780ca334d0d4cfd86957558007e0`
- Vendored subtree: `linuxdoom-1.10`
- Canonical `git archive <commit>:linuxdoom-1.10` SHA-256:
  `cfedcce911d1903dacdb776d92090238e88768098a33215b58d1c4a4c918b20c`
- Canonical staged-tree SHA-256 used by `prepare_engine.py`:
  `2eb85bbb2a0c3d011d18a20f9220a078eacc110abc22fda13c15ed5218611b46`
- License: GNU GPL version 2, preserved as
  `vendor/id-doom/LICENSE-GPL-2.0.txt`

## FPDoom patchset

- Repository: `https://github.com/ilyakurdyukov/fpdoom`
- Commit: `c1e1746cf8b3465e1a533c8012f1a2254e8d1320`
- Commit date: `2026-05-09T19:12:15+07:00`
- `doom.patch` SHA-256:
  `c290f037e05eee3ef94aefd0f0cc5beba516635a9069ef498d68397d30fe21d3`
- Patchset license SHA-256:
  `6b0382b16279f26ff69014300541967a356a666eb0b91b422f6862f6b7dad17e`
- Patchset license: Unlicense, preserved as
  `vendor/fpdoom/LICENSE-UNLICENSE.txt`

The patched Doom engine remains a derivative of GPL-licensed Doom and must be
treated as GPL software. The initial WiPhone work therefore builds a standalone
app0 benchmark and does not link the engine into the regular WiPhone UI binary.

## Game assets

No IWAD, PWAD, demo, ZIP archive, firmware dump, credentials, or user data is
stored below `tools/fpdoom`. Hardware and host runs receive the private fixture
path explicitly. Do not add `doom1.wad` or any other proprietary game asset to
this tree.
