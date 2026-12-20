#!/usr/bin/env python3
"""Focused host tests for the SYSSTD240V1 profile, oracle and generator."""

from __future__ import annotations

import copy
import json
from pathlib import Path
import subprocess
import sys
import unittest

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import generate_profile
import reference_oracle
from profile_v1_generated import PROFILE


class SystemBenchmarkProfileTests(unittest.TestCase):

    def test_generated_artifacts_are_current(self) -> None:
        completed = subprocess.run(
            [sys.executable, str(HERE / "generate_profile.py"), "--check"],
            capture_output=True,
            text=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_profile_crc_is_reproducible_from_json(self) -> None:
        source = json.loads((HERE / "profile_v1.json").read_text(encoding="utf-8"))
        blob = generate_profile.storage_blob(source)
        standard = generate_profile.crc32_ieee(
            (generate_profile.standard_profile_bytes(source, blob),)
        )
        extended = generate_profile.crc32_ieee(
            (generate_profile.extended_profile_bytes(source),)
        )
        self.assertEqual(f"0x{standard:08X}",
                         PROFILE["generated"]["standard_profile_crc32"])
        self.assertEqual(f"0x{extended:08X}",
                         PROFILE["generated"]["extended_profile_crc32"])

    def test_crc_contract_known_vector(self) -> None:
        crc = reference_oracle.Crc32()
        crc.add_bytes(b"123456789")
        self.assertEqual(crc.finish(), 0xCBF43926)

    def test_fixed_order_and_freeze_gate(self) -> None:
        self.assertEqual(
            [test["symbol"] for test in PROFILE["standard"]["tests"]],
            generate_profile.EXPECTED_TESTS,
        )
        self.assertEqual(PROFILE["standard"]["warmups"], 1)
        self.assertEqual(PROFILE["standard"]["repetitions"], 9)
        frozen = PROFILE["standard"]["freeze_state"] == "FROZEN"
        self.assertEqual(reference_oracle.official_pass_allowed(), frozen)
        for test in PROFILE["standard"]["tests"]:
            self.assertEqual(test["golden_state"],
                             "FROZEN" if frozen else "PRECALIBRATION")
            if frozen:
                self.assertGreater(test["reference_time_us"], 0)
            else:
                self.assertIsNone(test["reference_time_us"])

    def test_geomean_unit_vectors(self) -> None:
        for vector in PROFILE["scoring"]["geomean_unit_vectors"]:
            self.assertEqual(reference_oracle.geometric_mean(vector["values"]),
                             vector["expected"])

    def test_individual_score_round_half_up(self) -> None:
        self.assertEqual(reference_oracle.individual_score(1, 16), 63)
        self.assertEqual(reference_oracle.individual_score(1000, 1000), 1000)
        with self.assertRaises(ValueError):
            reference_oracle.individual_score(1000, 0)
        with self.assertRaises(ValueError):
            reference_oracle.individual_score(1000001, 1)

    def test_frozen_profile_exports_strict_host_contract(self) -> None:
        source = json.loads((HERE / "profile_v1.json").read_text(encoding="utf-8"))
        frozen = copy.deepcopy(source)
        frozen["standard"]["freeze_state"] = "FROZEN"
        frozen["standard"]["hardware"]["supported_hardware_crc32"] = [
            "0x12345678"
        ]
        for index, test in enumerate(frozen["standard"]["tests"]):
            test["golden_state"] = "FROZEN"
            test["expected_crc32"] = index + 1
            test["reference_time_us"] = 1000 + index
        generate_profile.validate(frozen)
        blob = generate_profile.storage_blob(frozen)
        profile_crc = generate_profile.crc32_ieee(
            (generate_profile.standard_profile_bytes(frozen, blob),)
        )
        extended_crc = generate_profile.crc32_ieee(
            (generate_profile.extended_profile_bytes(frozen),)
        )
        namespace: dict[str, object] = {}
        exec(generate_profile.python_mirror_text(
            frozen, profile_crc, extended_crc,
            generate_profile.crc32_ieee((blob,))), namespace)
        contract = namespace["SYSTEM_BENCHMARK_HOST_CONTRACT"]
        self.assertEqual(contract["supported_hardware_crcs"], ("12345678",))
        self.assertEqual(contract["geomean"]((500, 2000)), 1000)
        self.assertEqual(
            contract["aggregate_work_crc"](contract["expected_test_crcs"]),
            contract["expected_work_crc"],
        )
        self.assertEqual(contract["baseline_delta"](1_000_000, 1),
                         (1 << 31) - 1)

    def test_frozen_profile_rejects_zero_reference(self) -> None:
        source = json.loads((HERE / "profile_v1.json").read_text(encoding="utf-8"))
        source["standard"]["freeze_state"] = "FROZEN"
        source["standard"]["hardware"]["supported_hardware_crc32"] = [1]
        for test in source["standard"]["tests"]:
            test["golden_state"] = "FROZEN"
            test["expected_crc32"] = 1
            test["reference_time_us"] = 1
        source["standard"]["tests"][0]["reference_time_us"] = 0
        with self.assertRaises(ValueError):
            generate_profile.validate(source)

    def test_numeric_ids_and_diagnostic_permissions_are_fixed(self) -> None:
        source = json.loads((HERE / "profile_v1.json").read_text(encoding="utf-8"))
        changed_domain = copy.deepcopy(source)
        changed_domain["standard"]["domains"][0]["id"] = 7
        with self.assertRaises(ValueError):
            generate_profile.validate(changed_domain)
        changed_test = copy.deepcopy(source)
        changed_test["standard"]["tests"][0]["id"] = 0x7777
        with self.assertRaises(ValueError):
            generate_profile.validate(changed_test)
        changed_permission = copy.deepcopy(source)
        changed_permission["extended"]["diagnostics"][1]["mask_bit"] = 16
        with self.assertRaises(ValueError):
            generate_profile.validate(changed_permission)

    def test_storage_asset_contract(self) -> None:
        storage = PROFILE["workloads"]["storage"]
        blob = reference_oracle.storage_blob()
        self.assertEqual(len(blob), storage["blob_bytes"])
        self.assertTrue(blob.startswith(storage["magic_ascii"].encode("ascii")))
        storage_test = next(
            test for test in PROFILE["standard"]["tests"]
            if test["symbol"] == "STORAGE_FLASH_READ")
        self.assertEqual(storage["blob_bytes"] * storage["read_repetitions"],
                         storage_test["workload_units"])
        crc = reference_oracle.Crc32()
        crc.add_bytes(blob)
        self.assertEqual(f"0x{crc.finish():08X}",
                         PROFILE["generated"]["storage_blob_crc32"])

    def test_host_safe_oracle_candidates(self) -> None:
        expected = {
            "CPU_INT_MIX": "0xACC40BFD",
            "CPU_Q16_FIR": "0x9437E4F5",
            "CPU_DUAL_INT_MIX": "0x61F0AA47",
            "MEMORY_INTERNAL_SEQUENTIAL": "0xED80D442",
            "MEMORY_INTERNAL_MEMCPY": "0xFADE6480",
            "MEMORY_PSRAM_SEQUENTIAL": "0xC0DAC3D9",
            "MEMORY_PSRAM_MEMCPY": "0x8C0399CC",
            "MEMORY_INTERNAL_TO_PSRAM": "0x1FB01F0A",
            "MEMORY_PSRAM_TO_INTERNAL": "0x93FDCD0B",
            "CODEC_MULAW": "0xDF7A479A",
            "CODEC_ALAW": "0xE7BED72C",
            "CODEC_G722": "0x00EBBFDF",
            "STORAGE_FLASH_READ": "0x4C1D1D16",
        }
        result = reference_oracle.candidates()
        for symbol, candidate in expected.items():
            self.assertEqual(result[symbol]["candidate_crc32"], candidate)
            self.assertEqual(result[symbol]["profile_golden_state"],
                             PROFILE["standard"]["freeze_state"])
        for symbol in ("CPU_FLOAT_POLY", "CPU_DOUBLE_POLY",
                       "GRAPHICS_SCENES", "DISPLAY_PUSH"):
            self.assertIsNone(result[symbol]["candidate_crc32"])
            self.assertEqual(result[symbol]["oracle"], "TARGET_ONLY")


if __name__ == "__main__":
    unittest.main()
