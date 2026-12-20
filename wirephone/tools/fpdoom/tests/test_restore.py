#!/usr/bin/env python3

import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]


class RestoreImageTests(unittest.TestCase):
    def test_pads_complete_app0_with_ff(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            temporary = Path(temporary_name)
            source = temporary / "regular.bin"
            source.write_bytes(b"\xE9" + bytes(range(1, 64)))
            digest = hashlib.sha256(source.read_bytes()).hexdigest()
            output = temporary / "restore.bin"
            subprocess.run(
                [
                    sys.executable,
                    str(TOOL_ROOT / "prepare_restore.py"),
                    "--regular-bin",
                    str(source),
                    "--expected-sha256",
                    digest,
                    "--output",
                    str(output),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertEqual(output.stat().st_size, 0x640000)
            with output.open("rb") as restored:
                self.assertEqual(restored.read(source.stat().st_size), source.read_bytes())
                self.assertEqual(restored.read(), b"\xFF" * (0x640000 - source.stat().st_size))
            manifest = json.loads(
                output.with_suffix(".bin.json").read_text(encoding="ascii")
            )
            self.assertEqual(manifest["app0_address"], 0x10000)
            self.assertEqual(manifest["regular_app"]["sha256"], digest)


if __name__ == "__main__":
    unittest.main()
