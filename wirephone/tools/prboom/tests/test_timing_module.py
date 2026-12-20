from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
VENDOR = TOOL_ROOT / "vendor" / "retro-go-prboom"

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "d_bench.h"
#include "d_bench_state.h"

static uint64_t fake_now;
static uint32_t state_gametic;
static int reports;

uint64_t I_BenchmarkNowUS(void)
{
    return fake_now;
}

boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error)
{
    *crc = UINT32_C(0xA5000000) | state_gametic;
    if (error != 0)
        *error = 0;
    return true;
}

void I_BenchmarkReport(const d_benchmark_result_t *result)
{
    static const uint32_t expected_tics[6] = {1, 93, 1000, 2500, 4000, 5026};
    unsigned i;

    ++reports;
    assert(result->valid);
    assert(result->error == 0);
    assert(result->gametics == 5026);
    assert(result->commands == 5026);
    assert(result->markers == 1);
    assert(result->g_tickers == 5026);
    assert(result->p_tickers == 5026);
    assert(result->samples == 5026);
    assert(result->elapsed_us == result->tic_us_sum);
    assert(result->elapsed_us != 0);
    assert(result->state_crc_format == 3);
    assert(result->state_crc32 == (UINT32_C(0xA5000000) | 5026u));
    for (i = 0; i < 6; ++i)
    {
        assert(result->checkpoint_tics[i] == expected_tics[i]);
        assert(result->checkpoint_crc32[i]
               == (UINT32_C(0xA5000000) | expected_tics[i]));
    }
}

int main(void)
{
    int gametic;

    fake_now = 100;
    D_BenchmarkReset();
    for (gametic = 0; gametic < 5026; ++gametic)
    {
        assert(D_BenchmarkCommandAt(fake_now, gametic));
        D_BenchmarkPTickerCompleted();
        D_BenchmarkGTickerCompleted();
        fake_now += (uint64_t)(gametic % 7 + 1);
        state_gametic = (uint32_t)gametic + 1u;
        D_BenchmarkCheckpoint(gametic + 1);
    }
    D_BenchmarkMarkerAt(fake_now, 5026);
    assert(D_BenchmarkDone());
    state_gametic = 5026;
    D_BenchmarkFinish(5026);
    assert(reports == 1);
    return 0;
}
'''


class TimingModuleTests(unittest.TestCase):
    def test_exact_command_marker_checkpoint_contract(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            temporary = Path(temporary_name)
            harness = temporary / "harness.c"
            binary = temporary / "timing-test"
            harness.write_text(HARNESS, encoding="ascii")
            subprocess.run(
                [
                    "cc", "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                    "-I", str(VENDOR), "-I", str(TOOL_ROOT / "shared"),
                    str(TOOL_ROOT / "shared" / "d_bench.c"),
                    str(harness), "-o", str(binary),
                ],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
