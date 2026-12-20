from __future__ import annotations

import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
TARGET = TOOL_ROOT / "target"
SHARED = TOOL_ROOT / "shared"


class TargetSourceContractTests(unittest.TestCase):
    def test_sketch_freezes_uart_cpu_and_dynamic_task_contract(self) -> None:
        source = (TARGET / "PrBoomBenchmark.ino").read_text(encoding="utf-8")
        for fragment in (
            "Serial.begin(WIPHONE_PRBOOM_UART_BAUD)",
            "getCpuFrequencyMhz() != WIPHONE_PRBOOM_CPU_FREQUENCY_MHZ",
            "xTaskCreatePinnedToCore",
            "PRBOOM_TASK_STACK_BYTES",
            "WIPHONE_PRBOOM_TASK_CORE",
            "WIPHONE_PRBOOM_TASK_PRIORITY",
            "static_assert(sizeof(StackType_t) == 1",
        ):
            self.assertIn(fragment, source)
        self.assertNotIn("xTaskCreateStatic", source)
        self.assertNotIn("ESP.restart", source)

    def test_target_platform_is_headless_and_cleans_before_reporting(self) -> None:
        source = (TARGET / "platform_esp32.c").read_text(encoding="utf-8")
        for fragment in (
            'static char argument2[] = WIPHONE_PRBOOM_WAD_VFS_PATH;',
            'static char argument5[] = "-nodraw";',
            'static char argument6[] = "-noblit";',
            'static char argument7[] = "-nosound";',
            'I_TargetFatal("VIDEO_INIT")',
            'I_TargetFatal("VIDEO_MODE")',
            "W_TargetShutdown();",
            "D_BenchmarkShutdown();",
            "Z_Close();",
            "heap_caps_check_integrity_all(false)",
            "esp_ptr_external_ram(states)",
            "esp_ptr_external_ram(mobjinfo)",
            "esp_ptr_external_ram(lumpinfo)",
            "D_TargetMutableTablesMatchROM()",
            "WIPHONE_PRBOOM_BUILD_ID",
            "WIPHONE_PRBOOM_SOURCE_SHA256",
            "tables_rom=%u",
            "released_valid",
            "Z_TargetAllocationCount() == 0",
            'wadmeta_psram=%u',
            'framebuffer_bytes=0"',
            '",video=0,audio=0,network=0\\n"',
        ):
            self.assertIn(fragment, source)
        self.assertLess(source.index("W_TargetShutdown();"), source.index("Z_Close();"))
        self.assertNotIn("abort(", source)

    def test_timing_array_uses_explicit_psram_allocation(self) -> None:
        source = (SHARED / "d_bench.c").read_text(encoding="utf-8")
        self.assertIn("D_BENCHMARK_MAX_TICS 8192u", source)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", source)
        self.assertIn("esp_ptr_external_ram", source)
        self.assertIn("D_BenchmarkEnsureTimingBuffer", source)
        self.assertNotIn("#define malloc", source)
        self.assertNotIn("#define calloc", source)

    def test_raw_wad_vfs_is_read_only_and_bounds_checked(self) -> None:
        source = "\n".join(
            (
                (TARGET / "RawWadVfs.cpp").read_text(encoding="utf-8"),
                (TARGET / "PrBoomBenchmark.ino").read_text(encoding="utf-8"),
            )
        )
        header = (TARGET / "RawWadVfs.h").read_text(encoding="utf-8")
        for fragment in (
            "WIPHONE_PRBOOM_WAD_ADDRESS",
            "WIPHONE_PRBOOM_WAD_SIZE",
            "esp_partition_read",
            "WIPHONE_PRBOOM_WAD_SHA256",
            "validateDirectory",
            "ESP_VFS_FLAG_CONTEXT_PTR",
        ):
            self.assertIn(fragment, source)
        self.assertIn("namespace WiPhonePrBoom", header)
        self.assertNotIn("esp_partition_write", source)
        self.assertNotIn("esp_partition_erase_range", source)

    def test_patch_routes_engine_owned_mutable_state_to_psram(self) -> None:
        source = "\n".join(
            (TOOL_ROOT / "patches" / name).read_text(encoding="utf-8")
            for name in (
                "0003-wiphone-esp32-target.patch",
                "0005-wiphone-dedicated-psram-state.patch",
            )
        )
        for fragment in (
            "MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT",
            "esp_ptr_external_ram",
            "Z_TargetAllInPsram",
            "romobjinfo",
            "mobjinfo = memcpy(Z_Malloc",
            "states = memcpy(Z_Malloc",
            "(Z_FreeTags)(PU_CACHE, PU_CACHE, 2)",
            "W_TargetCloseFiles",
        ):
            self.assertIn(fragment, source)
        self.assertNotIn("+#define malloc", source)
        self.assertNotIn("+#define calloc", source)

    def test_state_stream_excludes_transient_search_scratch(self) -> None:
        source = (SHARED / "d_bench_state.c").read_text(encoding="utf-8")
        header = (SHARED / "d_bench_state.h").read_text(encoding="utf-8")
        self.assertIn("D_BENCHMARK_STATE_CRC_FORMAT 3u", header)
        self.assertNotIn("node->visited", source)

    def test_engine_correctness_patch_is_explicit_and_target_verified(self) -> None:
        source = (
            TOOL_ROOT / "patches" / "0006-wiphone-deterministic-state-tables.patch"
        ).read_text(encoding="utf-8")
        self.assertEqual(source.count("UINT32_C(1) << i"), 3)
        self.assertNotIn("+(1 << i)", source)
        self.assertIn("D_TargetMutableTablesMatchROM", source)
        self.assertIn("memcmp(states, rostates", source)
        self.assertIn("memcmp(mobjinfo, romobjinfo", source)
        self.assertLess(
            source.index("D_TargetMutableTablesMatchROM()"),
            source.index("D_DoomLoop();"),
        )

    def test_hardware_runner_binds_artifact_and_releases_dtr_for_reset(self) -> None:
        source = (TOOL_ROOT / "hardware_runner.py").read_text(encoding="utf-8")
        for fragment in (
            'parser.add_argument("--manifest", required=True',
            "load_artifact_identity",
            'fields["bid"]',
            'fields["sid"]',
            'getattr(termios, "TIOCM_DTR"',
            "rts_value | dtr_value",
        ):
            self.assertIn(fragment, source)

    def test_benchmark_rng_seed_is_fixed_without_changing_normal_prboom(self) -> None:
        patch = (
            TOOL_ROOT / "patches" /
            "0007-wiphone-deterministic-benchmark-rngseed.patch"
        ).read_text(encoding="utf-8")
        benchmark = (SHARED / "d_bench.h").read_text(encoding="utf-8")
        self.assertIn("D_BENCHMARK_RNGSEED UINT32_C(1993)", benchmark)
        self.assertIn("#ifdef WIPHONE_PRBOOM_BENCHMARK", patch)
        self.assertIn("rngseed = D_BENCHMARK_RNGSEED;", patch)
        self.assertLess(
            patch.index("rngseed = D_BENCHMARK_RNGSEED;"),
            patch.index("G_InitNew(skill, episode, map);"),
        )
        self.assertNotIn("-  rngseed +=", patch)
        self.assertNotIn("+  rngseed +=", patch)

    def test_wad_metadata_patch_uses_dedicated_psram_helpers(self) -> None:
        source = (
            TOOL_ROOT / "patches" / "0004-wiphone-psram-wad-metadata.patch"
        ).read_text(encoding="utf-8")
        for fragment in (
            "W_MetadataMalloc",
            "W_MetadataRealloc",
            "MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT",
            "esp_ptr_external_ram",
            "W_TargetShutdown",
        ):
            self.assertIn(fragment, source)
        self.assertNotIn("+#define malloc", source)
        self.assertNotIn("+#define realloc", source)


if __name__ == "__main__":
    unittest.main()
