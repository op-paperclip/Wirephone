#!/usr/bin/env python3
"""Focused host-only tests for reproducible system benchmark build identity."""

from __future__ import annotations

import dataclasses
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build as benchmark_build  # noqa: E402


def make_sfx_wad(samples: bytes = b"\x01\x02") -> bytes:
    payload = struct.pack("<HHI", 3, 11_025, len(samples)) + samples
    directory_offset = 12 + len(payload)
    return (
        struct.pack("<4sII", b"PWAD", 1, directory_offset)
        + payload
        + struct.pack("<II8s", 12, len(payload), b"DSPISTOL")
    )


class BuildIdentityTests(unittest.TestCase):
    def make_repository(self) -> tuple[tempfile.TemporaryDirectory[str], Path]:
        temporary = tempfile.TemporaryDirectory()
        repository = Path(temporary.name)
        (repository / "WiPhone.ino").write_text("void setup() {}\nvoid loop() {}\n")
        return temporary, repository

    def test_generated_profile_freshness_is_a_build_gate(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        generator = repository / "tools/system_benchmark/generate_profile.py"
        generator.parent.mkdir(parents=True)
        generator.write_text("raise SystemExit(0)\n")
        benchmark_build.validate_generated_profile(repository)

        generator.write_text(
            "import sys\nprint('generated file differs', file=sys.stderr)\n"
            "raise SystemExit(1)\n"
        )
        with self.assertRaisesRegex(
            benchmark_build.BuildError, "generated System Benchmark profile is stale"
        ):
            benchmark_build.validate_generated_profile(repository)

    def test_path_filtering(self) -> None:
        included = (
            "WiPhone.ino",
            "config.h",
            "partitions.csv",
            "src/feature/code.cpp",
            "src/feature/asset.h",
            "src/feature/startup.S",
            "src/feature/layout.ld",
        )
        excluded = (
            ".git/objects/fake.cpp",
            "build/generated.cpp",
            "src/build/generated.cpp",
            "src/.cache/generated.h",
            "tools/helper.cpp",
            "data/generated.h",
            "firmware.bin",
            "src/system_benchmark/SystemBenchmarkBuildIdentity.h",
            "../outside.cpp",
            "/absolute.cpp",
        )
        for path in included:
            with self.subTest(path=path):
                self.assertTrue(benchmark_build.is_compiler_input(path))
        for path in excluded:
            with self.subTest(path=path):
                self.assertFalse(benchmark_build.is_compiler_input(path))

    def test_managed_build_directory_is_stable_and_safe(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build_id = "B1-0123456789ABCDEF"
            expected = root / "identity-build-b1-0123456789abcdef"
            with benchmark_build.managed_build_directory(root, build_id) as directory:
                self.assertEqual(directory, expected)
                self.assertTrue((directory / ".wiphone-managed-build").is_file())
            self.assertFalse(expected.exists())

            expected.mkdir()
            with self.assertRaisesRegex(
                benchmark_build.BuildError, "refusing to replace unmanaged"
            ):
                with benchmark_build.managed_build_directory(root, build_id):
                    pass

    def test_linker_script_precedes_default_and_wraps_psram_heap(self) -> None:
        sketch = Path("/tmp/WiPhone")
        build = Path("/tmp/build")
        command = benchmark_build._compile_command(
            sketch,
            build,
            Path("/tmp/arduino-cli.yaml"),
            benchmark_build.Flavor.REGULAR,
            None,
        )
        properties = [
            command[index + 1]
            for index, token in enumerate(command[:-1])
            if token == "--build-property"
        ]
        linker = next(
            value for value in properties if value.startswith("compiler.c.elf.flags=")
        )
        custom = str(sketch / benchmark_build.DOOM_PSRAM_LINKER_PATH)
        self.assertLess(linker.index(f"-T{custom}"), linker.index("-T esp32_out.ld"))
        extra = next(
            value
            for value in properties
            if value.startswith("compiler.c.elf.extra_flags=")
        )
        self.assertIn("-Wl,-Map,/tmp/build/WiPhone.ino.map", extra)
        self.assertIn(
            "-Wl,--wrap=esp_spiram_add_to_heapalloc",
            extra,
        )

    def test_inputs_are_sorted_and_profile_hashes_are_explicit(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        files = {
            "src/zeta.h": b"zeta\n",
            "src/alpha.cpp": b"int alpha;\n",
            "src/system_benchmark/SystemBenchmarkProfile.h": b"// generated\n",
            "tools/system_benchmark/profile_v1.json": b'{"schema":1}\n',
            "tools/system_benchmark/profile_v1_generated.py": b"SCHEMA = 1\n",
        }
        for relative_path, content in reversed(tuple(files.items())):
            path = repository / relative_path
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)

        snapshot = benchmark_build.snapshot_repository(repository)
        input_paths = [item.path for item in snapshot.compiler_inputs]
        self.assertEqual(input_paths, sorted(input_paths))
        self.assertEqual(
            [item.path for item in snapshot.profile_json_inputs],
            ["tools/system_benchmark/profile_v1.json"],
        )
        self.assertEqual(
            [item.path for item in snapshot.profile_generated_inputs],
            [
                "src/system_benchmark/SystemBenchmarkProfile.h",
                "tools/system_benchmark/profile_v1_generated.py",
            ],
        )
        manifest = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.REGULAR
        )
        profile_entry = manifest["identity"]["profile"]["json"][0]
        self.assertEqual(profile_entry["sha256"], hashlib.sha256(files[profile_entry["path"]]).hexdigest())

    def test_dirty_and_relevant_untracked_content_changes_identity(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        (repository / "src").mkdir()
        tracked_header = repository / "src/tracked.h"
        tracked_header.write_text("#define VALUE 1\n")
        subprocess.run(["git", "init", "-q", str(repository)], check=True)
        subprocess.run(
            ["git", "-C", str(repository), "config", "user.email", "tests@example.invalid"],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(repository), "config", "user.name", "Build Tests"],
            check=True,
        )
        subprocess.run(["git", "-C", str(repository), "add", "--", "."], check=True)
        subprocess.run(
            ["git", "-C", str(repository), "commit", "-q", "-m", "fixture"], check=True
        )

        clean_snapshot = benchmark_build.snapshot_repository(repository)
        clean_manifest = benchmark_build.create_build_manifest(
            clean_snapshot, benchmark_build.Flavor.REGULAR
        )
        self.assertEqual(clean_snapshot.provenance["state"], "clean")

        tracked_header.write_text("#define VALUE 2\n")
        dirty_snapshot = benchmark_build.snapshot_repository(repository)
        dirty_manifest = benchmark_build.create_build_manifest(
            dirty_snapshot, benchmark_build.Flavor.REGULAR
        )
        self.assertEqual(dirty_snapshot.provenance["state"], "dirty")
        self.assertNotEqual(clean_manifest["build_id"], dirty_manifest["build_id"])

        untracked_header = repository / "src/untracked.h"
        untracked_header.write_text("#define EXTRA 1\n")
        untracked_snapshot = benchmark_build.snapshot_repository(repository)
        untracked_manifest = benchmark_build.create_build_manifest(
            untracked_snapshot, benchmark_build.Flavor.REGULAR
        )
        self.assertIn("src/untracked.h", untracked_snapshot.provenance["relevant_untracked"])
        self.assertNotEqual(dirty_manifest["build_id"], untracked_manifest["build_id"])

    def test_flavor_and_build_id_contract(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        snapshot = benchmark_build.snapshot_repository(repository)
        regular = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.REGULAR
        )
        harness = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.HARNESS
        )

        self.assertNotEqual(regular["build_id"], harness["build_id"])
        self.assertEqual(
            harness["identity"]["build_properties"],
            [
                "upload.maximum_size=3080192",
                "compiler.c.extra_flags=-fsigned-char -fno-common -fwrapv -fno-strict-overflow",
                "compiler.cpp.extra_flags=-DWIPHONE_TEST_HARNESS",
            ],
        )
        for manifest in (regular, harness):
            canonical = benchmark_build.canonical_json_bytes(manifest["identity"])
            expected_digest = hashlib.sha256(canonical).hexdigest()
            self.assertEqual(manifest["manifest_sha256"], expected_digest)
            self.assertEqual(manifest["build_id"], "B1-" + expected_digest[:16].upper())
            self.assertRegex(manifest["build_id"], r"^B1-[0-9A-F]{16}$")

    def test_artifact_hash_and_layout_are_external(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        snapshot = benchmark_build.snapshot_repository(repository)
        manifest = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.REGULAR
        )

        build_directory = repository.parent / (repository.name + "-build")
        output_directory = repository.parent / (repository.name + "-output")
        build_directory.mkdir()
        output_directory.mkdir()
        self.addCleanup(lambda: shutil.rmtree(build_directory))
        self.addCleanup(lambda: shutil.rmtree(output_directory))
        binary = b"firmware-image"
        (build_directory / "WiPhone.ino.bin").write_bytes(binary)
        (build_directory / "WiPhone.ino.elf").write_bytes(b"elf")
        (build_directory / "WiPhone.ino.partitions.bin").write_bytes(b"partitions")
        build_manifest_path = output_directory / "build-manifest.json"
        benchmark_build.write_json(build_manifest_path, manifest)

        benchmark_build.copy_artifacts_and_write_manifest(
            build_directory,
            output_directory,
            build_manifest_path,
            manifest,
        )
        artifact_manifest = json.loads(
            (output_directory / "artifact-manifest.json").read_text()
        )
        app = next(
            entry
            for entry in artifact_manifest["artifacts"]
            if entry["path"] == "WiPhone.ino.bin"
        )
        self.assertEqual(app["sha256"], hashlib.sha256(binary).hexdigest())
        self.assertEqual(app["size"], len(binary))
        self.assertEqual(app["flash_offset"], 0x10000)
        self.assertEqual(app["maximum_size"], 0x2F0000)
        self.assertNotIn("artifacts", manifest)

    def test_doom_sfx_is_hashed_staged_and_path_independent(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        generator = repository / benchmark_build.DOOM_SFX_GENERATOR_PATH
        generator.parent.mkdir(parents=True)
        generator.write_text("# fixture generator\n")
        snapshot = benchmark_build.snapshot_repository(repository)

        first_path = repository.parent / f"{repository.name}-first.wad"
        second_path = repository.parent / f"{repository.name}-second.wad"
        first_path.write_bytes(make_sfx_wad())
        second_path.write_bytes(make_sfx_wad())
        self.addCleanup(first_path.unlink)
        self.addCleanup(second_path.unlink)

        first = benchmark_build.snapshot_doom_sfx(repository, first_path)
        second = benchmark_build.snapshot_doom_sfx(repository, second_path)
        self.assertEqual(first, second)
        manifest = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.HARNESS, first
        )
        serialized = benchmark_build.canonical_json_bytes(manifest)
        self.assertNotIn(str(first_path).encode(), serialized)
        self.assertEqual(manifest["identity"]["doom_sfx"]["catalog"]["lumps"], 1)
        self.assertIn(
            "-DWIPHONE_DOOM_EMBEDDED_SFX",
            " ".join(manifest["identity"]["build_properties"]),
        )

        sketch_root = repository.parent / f"{repository.name}-stage"
        sketch = sketch_root / "WiPhone"
        self.addCleanup(lambda: shutil.rmtree(sketch_root))
        benchmark_build.stage_sketch(
            sketch, snapshot.compiler_inputs, manifest, first
        )
        generated = sketch / benchmark_build.DOOM_SFX_INCLUDE_PATH
        self.assertEqual(generated.read_bytes(), first.generated_include.content)
        self.assertFalse(any(sketch.rglob("*.wad")))

    def test_doom_sfx_content_changes_build_id(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        generator = repository / benchmark_build.DOOM_SFX_GENERATOR_PATH
        generator.parent.mkdir(parents=True)
        generator.write_text("# fixture generator\n")
        snapshot = benchmark_build.snapshot_repository(repository)
        wad_path = repository.parent / f"{repository.name}-sound.wad"
        self.addCleanup(wad_path.unlink)

        wad_path.write_bytes(make_sfx_wad(b"a"))
        first = benchmark_build.create_build_manifest(
            snapshot,
            benchmark_build.Flavor.REGULAR,
            benchmark_build.snapshot_doom_sfx(repository, wad_path),
        )
        wad_path.write_bytes(make_sfx_wad(b"b"))
        second = benchmark_build.create_build_manifest(
            snapshot,
            benchmark_build.Flavor.REGULAR,
            benchmark_build.snapshot_doom_sfx(repository, wad_path),
        )
        self.assertNotEqual(first["build_id"], second["build_id"])

    def test_repository_local_doom_sfx_wad_is_rejected(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        generator = repository / benchmark_build.DOOM_SFX_GENERATOR_PATH
        generator.parent.mkdir(parents=True)
        generator.write_text("# fixture generator\n")
        wad_path = repository / "sound.wad"
        wad_path.write_bytes(make_sfx_wad())
        with self.assertRaisesRegex(benchmark_build.BuildError, "outside"):
            benchmark_build.snapshot_doom_sfx(repository, wad_path)

    def test_app_binary_must_end_before_doom_wad(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        snapshot = benchmark_build.snapshot_repository(repository)
        manifest = benchmark_build.create_build_manifest(
            snapshot, benchmark_build.Flavor.REGULAR
        )
        build_directory = repository.parent / f"{repository.name}-oversize-build"
        output_directory = repository.parent / f"{repository.name}-oversize-output"
        build_directory.mkdir()
        output_directory.mkdir()
        self.addCleanup(lambda: shutil.rmtree(build_directory))
        self.addCleanup(lambda: shutil.rmtree(output_directory))
        (build_directory / "WiPhone.ino.bin").write_bytes(
            b"\0" * (benchmark_build.APP0_MAX_SIZE + 1)
        )
        manifest_path = output_directory / "build-manifest.json"
        benchmark_build.write_json(manifest_path, manifest)
        with self.assertRaisesRegex(benchmark_build.BuildError, "exceeds"):
            benchmark_build.copy_artifacts_and_write_manifest(
                build_directory,
                output_directory,
                manifest_path,
                manifest,
            )

    def test_provenance_is_informational(self) -> None:
        temporary, repository = self.make_repository()
        self.addCleanup(temporary.cleanup)
        snapshot = benchmark_build.snapshot_repository(repository)
        clean = dataclasses.replace(
            snapshot, provenance={"git_head": "a" * 40, "state": "clean"}
        )
        dirty = dataclasses.replace(
            snapshot,
            provenance={
                "git_head": "b" * 40,
                "relevant_untracked": [],
                "state": "dirty",
            },
        )
        clean_manifest = benchmark_build.create_build_manifest(
            clean, benchmark_build.Flavor.REGULAR
        )
        dirty_manifest = benchmark_build.create_build_manifest(
            dirty, benchmark_build.Flavor.REGULAR
        )
        self.assertEqual(clean_manifest["manifest_sha256"], dirty_manifest["manifest_sha256"])
        self.assertEqual(clean_manifest["build_id"], dirty_manifest["build_id"])


if __name__ == "__main__":
    unittest.main()
