#!/usr/bin/env python3
"""Extract deterministic Doom DMX sound data for temporary firmware staging."""

from __future__ import annotations

import dataclasses
import hashlib
import re
import struct
from typing import Iterable


class DoomSfxError(ValueError):
    """Raised when a WAD cannot provide a safe embedded SFX pack."""


@dataclasses.dataclass(frozen=True)
class DoomSfxLump:
    name: str
    sample_rate: int
    samples: bytes = dataclasses.field(repr=False)


@dataclasses.dataclass(frozen=True)
class DoomMusicLump:
    name: str
    data: bytes = dataclasses.field(repr=False)


@dataclasses.dataclass(frozen=True)
class GeneratedDoomSfx:
    include: bytes = dataclasses.field(repr=False)
    catalog_sha256: str
    lump_count: int
    pcm_bytes: int
    music_count: int
    music_bytes: int


_WAD_HEADER = struct.Struct("<4sII")
_WAD_DIRECTORY_ENTRY = struct.Struct("<II8s")
_DMX_HEADER = struct.Struct("<HHI")
_VALID_NAME = re.compile(r"DS[A-Z0-9_]{1,6}\Z")
_VALID_MUSIC_NAME = re.compile(r"D_[A-Z0-9_]{1,6}\Z")
_MUS_MAGIC = b"MUS\x1a"
_MAX_LUMPS = 100_000
_MAX_SFX_BYTES = 1_048_576
_MAX_MUSIC_BYTES = 512_000


def _checked_range(offset: int, size: int, limit: int, label: str) -> None:
    if offset < 0 or size < 0 or offset > limit or size > limit - offset:
        raise DoomSfxError(f"{label} lies outside the WAD")


def parse_sfx_wad(content: bytes) -> tuple[DoomSfxLump, ...]:
    if len(content) < _WAD_HEADER.size:
        raise DoomSfxError("WAD header is truncated")
    magic, lump_count, directory_offset = _WAD_HEADER.unpack_from(content)
    if magic not in (b"IWAD", b"PWAD"):
        raise DoomSfxError("WAD magic must be IWAD or PWAD")
    if lump_count > _MAX_LUMPS:
        raise DoomSfxError("WAD directory has too many entries")
    directory_size = lump_count * _WAD_DIRECTORY_ENTRY.size
    _checked_range(directory_offset, directory_size, len(content), "WAD directory")

    sounds: dict[str, DoomSfxLump] = {}
    for index in range(lump_count):
        offset = directory_offset + index * _WAD_DIRECTORY_ENTRY.size
        data_offset, data_size, raw_name = _WAD_DIRECTORY_ENTRY.unpack_from(
            content, offset
        )
        raw_name = raw_name.rstrip(b"\0")
        try:
            name = raw_name.decode("ascii").upper()
        except UnicodeDecodeError as error:
            if raw_name[:2].upper() == b"DS":
                raise DoomSfxError(f"SFX name at directory index {index} is not ASCII") from error
            continue
        if not name.startswith("DS"):
            continue
        if not _VALID_NAME.fullmatch(name):
            raise DoomSfxError(f"invalid SFX lump name: {name!r}")
        if name in sounds:
            raise DoomSfxError(f"duplicate SFX lump: {name}")
        _checked_range(data_offset, data_size, len(content), f"SFX lump {name}")
        if data_size < _DMX_HEADER.size:
            raise DoomSfxError(f"SFX lump {name} has no complete DMX header")
        encoding, sample_rate, sample_count = _DMX_HEADER.unpack_from(
            content, data_offset
        )
        if encoding != 3:
            raise DoomSfxError(f"SFX lump {name} has unsupported encoding {encoding}")
        if sample_rate < 4_000 or sample_rate > 48_000:
            raise DoomSfxError(f"SFX lump {name} has invalid rate {sample_rate}")
        if sample_count == 0 or sample_count != data_size - _DMX_HEADER.size:
            raise DoomSfxError(
                f"SFX lump {name} sample count does not match its payload"
            )
        samples = content[
            data_offset + _DMX_HEADER.size : data_offset + data_size
        ]
        sounds[name] = DoomSfxLump(name[2:], sample_rate, samples)

    if "DSPISTOL" not in sounds:
        raise DoomSfxError("WAD does not contain a usable DSPISTOL fallback")
    total_bytes = sum(len(sound.samples) for sound in sounds.values())
    if total_bytes > _MAX_SFX_BYTES:
        raise DoomSfxError(
            f"SFX payload is {total_bytes} bytes, exceeds {_MAX_SFX_BYTES}"
        )
    return tuple(sorted(sounds.values(), key=lambda sound: sound.name))


def parse_music_wad(content: bytes) -> tuple[DoomMusicLump, ...]:
    # Header/directory bounds are validated by parse_sfx_wad; re-derive here so
    # this stays independently callable.
    magic, lump_count, directory_offset = _WAD_HEADER.unpack_from(content)
    if magic not in (b"IWAD", b"PWAD"):
        raise DoomSfxError("WAD magic must be IWAD or PWAD")
    directory_size = lump_count * _WAD_DIRECTORY_ENTRY.size
    _checked_range(directory_offset, directory_size, len(content), "WAD directory")

    songs: dict[str, DoomMusicLump] = {}
    for index in range(lump_count):
        offset = directory_offset + index * _WAD_DIRECTORY_ENTRY.size
        data_offset, data_size, raw_name = _WAD_DIRECTORY_ENTRY.unpack_from(
            content, offset
        )
        raw_name = raw_name.rstrip(b"\0")
        try:
            name = raw_name.decode("ascii").upper()
        except UnicodeDecodeError:
            continue
        if not name.startswith("D_"):
            continue
        if not _VALID_MUSIC_NAME.fullmatch(name):
            raise DoomSfxError(f"invalid music lump name: {name!r}")
        _checked_range(data_offset, data_size, len(content), f"music lump {name}")
        data = content[data_offset : data_offset + data_size]
        # Only MUS lumps are embedded; the runtime converts MUS->MIDI. Skip
        # anything else (MIDI, empty, PC-speaker leftovers) so unplayable bytes
        # never reach flash.
        if data[:4] != _MUS_MAGIC:
            continue
        if name in songs:
            raise DoomSfxError(f"duplicate music lump: {name}")
        songs[name] = DoomMusicLump(name[2:], data)

    total_bytes = sum(len(song.data) for song in songs.values())
    if total_bytes > _MAX_MUSIC_BYTES:
        raise DoomSfxError(
            f"music payload is {total_bytes} bytes, exceeds {_MAX_MUSIC_BYTES}"
        )
    return tuple(sorted(songs.values(), key=lambda song: song.name))


def _catalog_hash(
    sounds: Iterable[DoomSfxLump], songs: Iterable[DoomMusicLump]
) -> str:
    digest = hashlib.sha256()
    digest.update(b"WIPHONE-DOOM-SFX\0V1\0")
    for sound in sounds:
        name = sound.name.encode("ascii")
        digest.update(struct.pack("<B", len(name)))
        digest.update(name)
        digest.update(struct.pack("<II", sound.sample_rate, len(sound.samples)))
        digest.update(sound.samples)
    digest.update(b"WIPHONE-DOOM-MUS\0V1\0")
    for song in songs:
        name = song.name.encode("ascii")
        digest.update(struct.pack("<B", len(name)))
        digest.update(name)
        digest.update(struct.pack("<I", len(song.data)))
        digest.update(song.data)
    return digest.hexdigest()


def _emit_blob(lines: list[str], symbol: str, payload: bytes) -> None:
    lines.append(f"static const uint8_t {symbol}[] __attribute__((aligned(4))) = {{")
    if not payload:
        lines.append("  0x00,")
    for offset in range(0, len(payload), 16):
        chunk = payload[offset : offset + 16]
        lines.append("  " + "".join(f"0x{value:02X}," for value in chunk))
    lines.append("};")


def render_sfx_include(
    sounds: tuple[DoomSfxLump, ...], songs: tuple[DoomMusicLump, ...]
) -> bytes:
    sfx_payload = b"".join(sound.samples for sound in sounds)
    music_payload = b"".join(song.data for song in songs)
    lines = ["// Generated by tools/system_benchmark/doom_sfx.py; do not edit."]

    _emit_blob(lines, "kDoomSfxPcm", sfx_payload)
    lines.append("static const DoomSfxEntry kDoomSfxEntries[] = {")
    offset = 0
    for sound in sounds:
        lines.append(
            f'  {{"{sound.name}", {offset}u, {len(sound.samples)}u, '
            f"{sound.sample_rate}u}},"
        )
        offset += len(sound.samples)
    lines.extend(
        (
            "};",
            f"static const uint32_t kDoomSfxEntryCount = {len(sounds)}u;",
            f"static const uint32_t kDoomSfxPcmBytes = {len(sfx_payload)}u;",
        )
    )

    _emit_blob(lines, "kDoomMusicBlob", music_payload)
    lines.append("static const DoomMusicEntry kDoomMusicEntries[] = {")
    offset = 0
    for song in songs:
        lines.append(f'  {{"{song.name}", {offset}u, {len(song.data)}u}},')
        offset += len(song.data)
    lines.extend(
        (
            "};",
            f"static const uint32_t kDoomMusicEntryCount = {len(songs)}u;",
            f"static const uint32_t kDoomMusicBytes = {len(music_payload)}u;",
            "",
        )
    )
    return "\n".join(lines).encode("ascii")


def generate_sfx_bundle(content: bytes) -> GeneratedDoomSfx:
    sounds = parse_sfx_wad(content)
    songs = parse_music_wad(content)
    return GeneratedDoomSfx(
        include=render_sfx_include(sounds, songs),
        catalog_sha256=_catalog_hash(sounds, songs),
        lump_count=len(sounds),
        pcm_bytes=sum(len(sound.samples) for sound in sounds),
        music_count=len(songs),
        music_bytes=sum(len(song.data) for song in songs),
    )
