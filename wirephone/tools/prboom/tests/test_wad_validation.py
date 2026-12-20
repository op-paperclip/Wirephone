from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOL_ROOT))

import build_host  # noqa: E402

# The IWAD is never stored in the repository. Point WIPHONE_DOOM_IWAD at your
# own copy to enable the tests that need it; they skip when it is not set.
FIXTURE = Path(os.environ.get("WIPHONE_DOOM_IWAD", "/nonexistent/doom.wad"))


class WadValidationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.profile, _ = build_host.load_profile(TOOL_ROOT / "profile.json")

    @unittest.skipUnless(FIXTURE.is_file(), "external pinned IWAD fixture is unavailable")
    def test_external_fixture_identity_and_demo_contract(self) -> None:
        metadata = build_host.validate_wad(FIXTURE, self.profile)
        self.assertEqual(metadata["demo_size"], 20118)
        self.assertEqual(metadata["demo_crc32"], "D23C5D35")

    def test_non_iwad_is_rejected_before_demo_read(self) -> None:
        with tempfile.TemporaryDirectory() as temporary_name:
            path = Path(temporary_name) / "not-an-iwad"
            path.write_bytes(b"not a wad")
            with self.assertRaises(build_host.BuildError):
                build_host.validate_wad(path, self.profile)


if __name__ == "__main__":
    unittest.main()
