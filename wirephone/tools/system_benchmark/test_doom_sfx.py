#!/usr/bin/env python3
"""Tests for deterministic Doom SFX extraction without private fixtures."""

from __future__ import annotations

import struct
import unittest

from doom_sfx import (
    DoomSfxError,
    generate_sfx_bundle,
    parse_music_wad,
    parse_sfx_wad,
)


def mus(payload: bytes = b"\x00" * 40) -> bytes:
    return b"MUS\x1a" + payload


def make_wad(lumps: list[tuple[str, bytes]]) -> bytes:
    data = bytearray(b"\0" * 12)
    directory: list[tuple[int, int, bytes]] = []
    for name, payload in lumps:
        offset = len(data)
        data.extend(payload)
        directory.append((offset, len(payload), name.encode("ascii").ljust(8, b"\0")))
    directory_offset = len(data)
    for entry in directory:
        data.extend(struct.pack("<II8s", *entry))
    struct.pack_into("<4sII", data, 0, b"PWAD", len(directory), directory_offset)
    return bytes(data)


def dmx(samples: bytes, rate: int = 11_025) -> bytes:
    return struct.pack("<HHI", 3, rate, len(samples)) + samples


class DoomSfxTests(unittest.TestCase):
    def test_extracts_only_sorted_sfx_payloads_deterministically(self) -> None:
        wad = make_wad(
            [
                ("MAP01", b"private map data"),
                ("DSSHOTGN", dmx(b"\x03\x04", 22_050)),
                ("DSPISTOL", dmx(b"\x01\x02")),
                ("D_E1M1", b"music"),
            ]
        )
        sounds = parse_sfx_wad(wad)
        self.assertEqual([sound.name for sound in sounds], ["PISTOL", "SHOTGN"])
        self.assertEqual([sound.sample_rate for sound in sounds], [11_025, 22_050])
        first = generate_sfx_bundle(wad)
        second = generate_sfx_bundle(wad)
        self.assertEqual(first, second)
        self.assertEqual(first.pcm_bytes, 4)
        self.assertEqual(first.lump_count, 2)
        self.assertNotIn(b"private map data", first.include)
        self.assertNotIn(b"music", first.include)
        self.assertIn(b'{"PISTOL", 0u, 2u, 11025u}', first.include)

    def test_rejects_missing_fallback(self) -> None:
        with self.assertRaisesRegex(DoomSfxError, "DSPISTOL"):
            parse_sfx_wad(make_wad([("DSSHOTGN", dmx(b"\x00"))]))

    def test_rejects_duplicate_and_truncated_sfx(self) -> None:
        with self.assertRaisesRegex(DoomSfxError, "duplicate"):
            parse_sfx_wad(
                make_wad(
                    [("DSPISTOL", dmx(b"a")), ("DSPISTOL", dmx(b"b"))]
                )
            )
        with self.assertRaisesRegex(DoomSfxError, "sample count"):
            parse_sfx_wad(
                make_wad(
                    [
                        (
                            "DSPISTOL",
                            struct.pack("<HHI", 3, 11_025, 5) + b"x",
                        )
                    ]
                )
            )

    def test_rejects_out_of_range_directory(self) -> None:
        wad = struct.pack("<4sII", b"IWAD", 1, 0xFFFFFFF0)
        with self.assertRaisesRegex(DoomSfxError, "directory"):
            parse_sfx_wad(wad)

    def test_extracts_music_lumps_sorted_without_prefix(self) -> None:
        wad = make_wad(
            [
                ("DSPISTOL", dmx(b"\x01\x02")),
                ("D_E1M1", mus(b"\xAA" * 40)),
                ("D_INTRO", mus(b"\xBB" * 20)),
                ("MAP01", b"not music"),
            ]
        )
        songs = parse_music_wad(wad)
        self.assertEqual([song.name for song in songs], ["E1M1", "INTRO"])
        bundle = generate_sfx_bundle(wad)
        self.assertEqual(bundle.music_count, 2)
        self.assertEqual(bundle.music_bytes, 44 + 24)  # includes 4-byte MUS magic
        self.assertIn(b'{"E1M1", 0u, 44u}', bundle.include)
        self.assertIn(b"kDoomMusicBlob", bundle.include)
        self.assertNotIn(b"not music", bundle.include)

    def test_skips_non_mus_music_lump(self) -> None:
        songs = parse_music_wad(
            make_wad([("DSPISTOL", dmx(b"\x01")), ("D_E1M1", b"MThd0000")])
        )
        self.assertEqual(songs, ())

    def test_music_optional_when_absent(self) -> None:
        bundle = generate_sfx_bundle(make_wad([("DSPISTOL", dmx(b"\x01\x02"))]))
        self.assertEqual(bundle.music_count, 0)
        self.assertEqual(bundle.music_bytes, 0)
        self.assertIn(b"kDoomMusicEntryCount = 0u", bundle.include)


if __name__ == "__main__":
    unittest.main()
