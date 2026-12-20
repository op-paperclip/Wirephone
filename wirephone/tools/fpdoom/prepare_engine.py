#!/usr/bin/env python3
"""Stage the pinned FPDoom-derived engine without copying game assets."""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

ID_DOOM_COMMIT = "a77dfb96cb91780ca334d0d4cfd86957558007e0"
FPDOOM_COMMIT = "c1e1746cf8b3465e1a533c8012f1a2254e8d1320"
FPDOOM_PATCH_SHA256 = "c290f037e05eee3ef94aefd0f0cc5beba516635a9069ef498d68397d30fe21d3"
ID_DOOM_TREE_SHA256 = "2eb85bbb2a0c3d011d18a20f9220a078eacc110abc22fda13c15ed5218611b46"
FORBIDDEN_SUFFIXES = {".bin", ".lmp", ".wad", ".zip"}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def tree_sha256(root: Path) -> str:
    digest = hashlib.sha256()
    for path in sorted(path for path in root.rglob("*") if path.is_file()):
        relative = path.relative_to(root).as_posix().encode("utf-8")
        content = path.read_bytes()
        digest.update(len(relative).to_bytes(4, "little"))
        digest.update(relative)
        digest.update(len(content).to_bytes(8, "little"))
        digest.update(content)
    return digest.hexdigest()


def apply_patch(root: Path, patch: Path) -> None:
    subprocess.run(
        [
            "git",
            "-C",
            str(root),
            "apply",
            "--whitespace=nowarn",
            "--",
            str(patch),
        ],
        check=True,
    )


def reject_assets(root: Path) -> None:
    assets = sorted(
        path.relative_to(root)
        for path in root.rglob("*")
        if path.is_file() and path.suffix.lower() in FORBIDDEN_SUFFIXES
    )
    if assets:
        joined = ", ".join(str(path) for path in assets)
        raise RuntimeError(f"staged tree contains forbidden assets: {joined}")


def stage(destination: Path) -> None:
    tool_root = Path(__file__).resolve().parent
    source = tool_root / "vendor" / "id-doom" / "linuxdoom-1.10"
    fpdoom_patch = tool_root / "vendor" / "fpdoom" / "doom.patch"
    wiphone_patch = tool_root / "patches" / "wiphone-headless.patch"
    runtime_patch = tool_root / "patches" / "wiphone-runtime.patch"
    canonical_state_patch = tool_root / "patches" / "wiphone-canonical-state.patch"
    esp32_memory_patch = tool_root / "patches" / "wiphone-esp32-memory.patch"

    if destination.exists():
        raise FileExistsError(f"destination already exists: {destination}")
    if tree_sha256(source) != ID_DOOM_TREE_SHA256:
        raise RuntimeError("vendored id Doom source tree checksum mismatch")
    if sha256(fpdoom_patch) != FPDOOM_PATCH_SHA256:
        raise RuntimeError("vendored FPDoom patch checksum mismatch")

    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary_root = Path(
        tempfile.mkdtemp(prefix=f".{destination.name}-", dir=destination.parent)
    )
    staged = temporary_root / "engine"
    try:
        shutil.copytree(source, staged)
        apply_patch(staged, fpdoom_patch)
        apply_patch(staged, wiphone_patch)
        apply_patch(staged, runtime_patch)
        apply_patch(staged, canonical_state_patch)
        apply_patch(staged, esp32_memory_patch)
        reject_assets(staged)

        provenance = {
            "id_doom_commit": ID_DOOM_COMMIT,
            "id_doom_tree_sha256": ID_DOOM_TREE_SHA256,
            "fpdoom_commit": FPDOOM_COMMIT,
            "fpdoom_patch_sha256": FPDOOM_PATCH_SHA256,
            "wiphone_headless_patch_sha256": sha256(wiphone_patch),
            "wiphone_runtime_patch_sha256": sha256(runtime_patch),
            "wiphone_canonical_state_patch_sha256": sha256(canonical_state_patch),
            "wiphone_esp32_memory_patch_sha256": sha256(esp32_memory_patch),
        }
        (staged / ".wiphone-provenance.json").write_text(
            json.dumps(provenance, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        staged.rename(destination)
    finally:
        shutil.rmtree(temporary_root, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    stage(args.destination.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
