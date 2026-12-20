#!/usr/bin/env python3
"""Stage the pinned Retro-Go PrBoom source and apply the owned patch queue."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

RETRO_GO_REPOSITORY = "https://github.com/ducalex/retro-go.git"
RETRO_GO_COMMIT = "4ced120669750ca7228fd0414211430c1d923166"
RETRO_GO_ROOT_TREE = "d946cdbb87b356bd4cb459b3a10c058f359cf998"
COMPONENT_PATH = "prboom-go/components/prboom"
UPSTREAM_COMPONENT_TREE = "374d0890cb2e9ea2fe804316ba5c4d08066e351c"
FILTERED_VENDOR_TREE = "b38aba8ea2121a0d8b3eeb1d37dde354f2ee4e68"
FILTERED_VENDOR_MANIFEST_SHA256 = (
    "6569fdb2a744a6e7ce414a183d0e58bd7e30ddfe108d8576f914ed33aa2774eb"
)
SOURCE_MANIFEST_SHA256 = (
    "a9c0d09c70a2404d385bbe41e2bf017d299f483ed1f5627441fd5659c32f73de"
)
EXCLUDED_UPSTREAM_ASSET = "data/doom1.wad"
EXCLUDED_UPSTREAM_ASSET_SHA256 = (
    "1d7d43be501e67d927e415e0b8f3e29c3bf33075e859721816f652a526cac771"
)
ALLOWED_VENDOR_ASSET = "data/prboom.wad"
ALLOWED_VENDOR_ASSET_SHA256 = (
    "b4dd3642932193cc42bca0ee98bf30004888ca4850d69e85023b8baacfba1d1d"
)
EXPECTED_VENDOR_FILES = 159


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_object_id(kind: str, payload: bytes) -> bytes:
    header = f"{kind} {len(payload)}\0".encode("ascii")
    return hashlib.sha1(header + payload).digest()


def git_tree_id(root: Path) -> str:
    """Compute a canonical SHA-1 Git tree without changing the parent repo."""

    def tree(directory: Path) -> bytes:
        entries: list[bytes] = []
        for path in sorted(directory.iterdir(), key=lambda item: os.fsencode(item.name)):
            if path.is_symlink():
                mode = b"120000"
                object_id = git_object_id("blob", os.fsencode(os.readlink(path)))
            elif path.is_dir():
                mode = b"40000"
                object_id = tree(path)
            else:
                mode = b"100755" if path.stat().st_mode & 0o111 else b"100644"
                object_id = git_object_id("blob", path.read_bytes())
            entries.append(mode + b" " + os.fsencode(path.name) + b"\0" + object_id)
        return git_object_id("tree", b"".join(entries))

    return tree(root).hex()


def manifest_lines(root: Path, paths: list[Path]) -> bytes:
    return b"".join(
        f"{sha256_file(path)}  {path.relative_to(root).as_posix()}\n".encode("ascii")
        for path in sorted(paths, key=lambda item: os.fsencode(item.relative_to(root).as_posix()))
    )


def full_manifest(root: Path) -> bytes:
    paths = [path for path in root.rglob("*") if path.is_file()]
    return manifest_lines(root, paths)


def source_paths(root: Path) -> list[Path]:
    selected = [
        path
        for path in root.iterdir()
        if path.is_file()
        and (path.name == "CMakeLists.txt" or path.suffix in {".c", ".h", ".inl"})
    ]
    selected.append(root / ALLOWED_VENDOR_ASSET)
    return selected


def verify_vendor(source: Path, source_manifest: Path) -> None:
    files = [path for path in source.rglob("*") if path.is_file()]
    if len(files) != EXPECTED_VENDOR_FILES:
        raise RuntimeError(
            f"vendored file count mismatch: expected {EXPECTED_VENDOR_FILES}, got {len(files)}"
        )
    if (source / EXCLUDED_UPSTREAM_ASSET).exists():
        raise RuntimeError("private upstream IWAD must not be vendored")
    if git_tree_id(source) != FILTERED_VENDOR_TREE:
        raise RuntimeError("vendored filtered Git tree mismatch")
    if hashlib.sha256(full_manifest(source)).hexdigest() != FILTERED_VENDOR_MANIFEST_SHA256:
        raise RuntimeError("vendored filtered file manifest mismatch")

    expected_source_manifest = manifest_lines(source, source_paths(source))
    if hashlib.sha256(expected_source_manifest).hexdigest() != SOURCE_MANIFEST_SHA256:
        raise RuntimeError("relevant source-surface manifest mismatch")
    if source_manifest.read_bytes() != expected_source_manifest:
        raise RuntimeError("vendor-source.sha256 does not match the vendored source surface")
    if sha256_file(source / ALLOWED_VENDOR_ASSET) != ALLOWED_VENDOR_ASSET_SHA256:
        raise RuntimeError("bundled GPL prboom.wad checksum mismatch")


def load_patch_queue(queue_path: Path) -> list[dict[str, str]]:
    queue = json.loads(queue_path.read_text(encoding="ascii"))
    if queue.get("schema") != 1 or set(queue) != {"schema", "patches"}:
        raise RuntimeError("invalid patch queue schema")
    patches = queue["patches"]
    if not isinstance(patches, list) or not patches:
        raise RuntimeError("patch queue must not be empty")
    for entry in patches:
        if set(entry) != {"file", "sha256"} or not isinstance(entry["file"], str):
            raise RuntimeError("invalid patch queue entry")
        if Path(entry["file"]).name != entry["file"]:
            raise RuntimeError("patch queue entries must be bare file names")
        if len(entry["sha256"]) != 64:
            raise RuntimeError("invalid patch SHA-256")
    return patches


def reject_assets(root: Path) -> None:
    forbidden: list[str] = []
    for path in root.rglob("*"):
        if not path.is_file():
            continue
        relative = path.relative_to(root).as_posix()
        suffix = path.suffix.lower()
        if suffix in {".lmp", ".bin", ".zip"}:
            forbidden.append(relative)
        elif suffix == ".wad" and relative != ALLOWED_VENDOR_ASSET:
            forbidden.append(relative)
    if forbidden:
        raise RuntimeError("staged tree contains forbidden assets: " + ", ".join(sorted(forbidden)))


def apply_patch(root: Path, patch: Path) -> None:
    subprocess.run(
        ["git", "-C", str(root), "apply", "--check", "--whitespace=nowarn", "--", str(patch)],
        check=True,
    )
    subprocess.run(
        ["git", "-C", str(root), "apply", "--whitespace=nowarn", "--", str(patch)],
        check=True,
    )


def stage(destination: Path) -> None:
    tool_root = Path(__file__).resolve().parent
    source = tool_root / "vendor" / "retro-go-prboom"
    source_manifest = tool_root / "vendor-source.sha256"
    patches_root = tool_root / "patches"
    queue_path = patches_root / "series.json"

    if destination.exists():
        raise FileExistsError(f"destination already exists: {destination}")
    verify_vendor(source, source_manifest)
    queue = load_patch_queue(queue_path)

    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary_root = Path(
        tempfile.mkdtemp(prefix=f".{destination.name}-", dir=destination.parent)
    )
    staged = temporary_root / "engine"
    try:
        shutil.copytree(source, staged)
        patch_provenance: list[dict[str, str]] = []
        for entry in queue:
            patch = patches_root / entry["file"]
            actual = sha256_file(patch)
            if actual != entry["sha256"]:
                raise RuntimeError(f"patch checksum mismatch: {entry['file']}")
            apply_patch(staged, patch)
            patch_provenance.append({"file": entry["file"], "sha256": actual})
        reject_assets(staged)

        provenance = {
            "component_path": COMPONENT_PATH,
            "excluded_upstream_asset": {
                "path": EXCLUDED_UPSTREAM_ASSET,
                "sha256": EXCLUDED_UPSTREAM_ASSET_SHA256,
            },
            "filtered_vendor_manifest_sha256": FILTERED_VENDOR_MANIFEST_SHA256,
            "filtered_vendor_tree": FILTERED_VENDOR_TREE,
            "patches": patch_provenance,
            "repository": RETRO_GO_REPOSITORY,
            "retro_go_commit": RETRO_GO_COMMIT,
            "retro_go_root_tree": RETRO_GO_ROOT_TREE,
            "source_manifest_sha256": SOURCE_MANIFEST_SHA256,
            "upstream_component_tree": UPSTREAM_COMPONENT_TREE,
        }
        (staged / ".wiphone-provenance.json").write_text(
            json.dumps(provenance, indent=2, sort_keys=True) + "\n",
            encoding="ascii",
        )
        staged.rename(destination)
    finally:
        shutil.rmtree(temporary_root, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    stage(args.destination.expanduser().resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
