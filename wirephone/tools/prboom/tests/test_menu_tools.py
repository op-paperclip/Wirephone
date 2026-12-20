#!/usr/bin/env python3

import hashlib
import struct
import sys
import unittest
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
MENU_ROOT = TOOL_ROOT / "menu"
sys.path.insert(0, str(MENU_ROOT))

import flash_menu
import reduce_iwad


class MenuFlashSafetyTests(unittest.TestCase):
    def test_command_has_one_write_and_only_app0_owned_addresses(self) -> None:
        command = flash_menu.build_flash_command(
            Path("/artifacts/WiPhone.ino.bin"),
            Path("/private/doom1-menu.wad"),
            Path("/dev/ttyUSB0"),
            921600,
            "wi-phone",
        )
        self.assertEqual(command.count("write_flash"), 1)
        self.assertNotIn("erase_flash", command)
        self.assertNotIn("erase_region", command)
        self.assertEqual(command[-4::2], ["0x10000", "0x300000"])


class MenuWadReductionTests(unittest.TestCase):
    @staticmethod
    def make_wad() -> bytes:
        lumps = [
            (b"D_E1M1", b"music"),
            (b"DSPISTOL", b"sound"),
            (b"PLAYPAL", b"palette"),
            (b"S_START", b""),
        ]
        data = bytearray(12)
        entries = []
        for name, payload in lumps:
            offset = len(data)
            data.extend(payload)
            entries.append((offset, len(payload), name.ljust(8, b"\0")))
        directory = len(data)
        for entry in entries:
            data.extend(struct.pack("<II8s", *entry))
        struct.pack_into("<4sII", data, 0, b"IWAD", len(entries), directory)
        return bytes(data)

    def test_audio_payloads_become_zero_length(self) -> None:
        source = self.make_wad()
        original_size = reduce_iwad.SOURCE_SIZE
        original_hash = reduce_iwad.SOURCE_SHA256
        try:
            reduce_iwad.SOURCE_SIZE = len(source)
            reduce_iwad.SOURCE_SHA256 = hashlib.sha256(source).hexdigest()
            output, removed_count, removed_bytes = reduce_iwad.reduce_iwad(source)
        finally:
            reduce_iwad.SOURCE_SIZE = original_size
            reduce_iwad.SOURCE_SHA256 = original_hash

        magic, count, directory = struct.unpack_from("<4sII", output)
        self.assertEqual((magic, count), (b"IWAD", 4))
        entries = {}
        for index in range(count):
            offset, size, name = struct.unpack_from(
                "<II8s", output, directory + index * 16
            )
            entries[name.rstrip(b"\0")] = (offset, size)
        self.assertEqual(entries[b"D_E1M1"][1], 0)
        self.assertEqual(entries[b"DSPISTOL"][1], 0)
        playpal_offset, playpal_size = entries[b"PLAYPAL"]
        self.assertEqual(output[playpal_offset : playpal_offset + playpal_size], b"palette")
        self.assertEqual((removed_count, removed_bytes), (2, 10))


if __name__ == "__main__":
    unittest.main()
