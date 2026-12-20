#!/usr/bin/env python3

import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]


class TimingModuleTests(unittest.TestCase):
    def test_boundary_samples_close_without_phantom_tic(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            temporary = Path(temporary_name)
            (temporary / "doomtype.h").write_text(
                "#ifndef DOOMTYPE_H\n#define DOOMTYPE_H\n"
                "typedef int boolean; enum { false = 0, true = 1 };\n#endif\n",
                encoding="ascii",
            )
            (temporary / "d_bench_state.h").write_text(
                "#include <stdint.h>\n#include \"doomtype.h\"\n"
                "boolean D_BenchmarkStateCRC(uint32_t*, const char**);\n",
                encoding="ascii",
            )
            harness = textwrap.dedent(
                """
                #include <stdint.h>
                #include <stdio.h>
                #include "d_bench.h"

                static d_benchmark_result_t captured;
                uint64_t I_BenchmarkNowUS(void) { return 0; }
                void I_BenchmarkReport(const d_benchmark_result_t *value) { captured = *value; }
                boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error) {
                    *crc = 0x12345678u; *error = 0; return true;
                }

                int main(void) {
                    D_BenchmarkReset();
                    if (!D_BenchmarkCommandAt(100, 0)) return 1;
                    if (!D_BenchmarkCommandAt(110, 1)) return 2;
                    if (!D_BenchmarkCommandAt(130, 2)) return 3;
                    D_BenchmarkMarkerAt(160, 3);
                    D_BenchmarkFinish(3);
                    if (!captured.valid || captured.gametics != 3 || captured.samples != 3) return 4;
                    if (captured.elapsed_us != 60 || captured.tic_us_sum != 60) return 5;
                    if (captured.tic_us_min != 10 || captured.tic_us_p50 != 20) return 6;
                    if (captured.tic_us_p95 != 30 || captured.tic_us_p99 != 30 || captured.tic_us_max != 30) return 7;
                    if (captured.state_crc32 != 0x12345678u) return 8;
                    return 0;
                }
                """
            )
            (temporary / "timing_test.c").write_text(harness, encoding="ascii")
            binary = temporary / "timing_test"
            completed = subprocess.run(
                [
                    "cc",
                    "-std=c99",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-I",
                    str(temporary),
                    "-I",
                    str(TOOL_ROOT / "shared"),
                    str(TOOL_ROOT / "shared" / "d_bench.c"),
                    str(temporary / "timing_test.c"),
                    "-o",
                    str(binary),
                ],
                check=False,
                capture_output=True,
                text=True,
            )
            if completed.returncode != 0:
                self.fail(completed.stderr)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
