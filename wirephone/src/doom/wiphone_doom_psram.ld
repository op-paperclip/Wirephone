SECTIONS
{
  .wiphone_doom_ext_bss 0x3F800000 (NOLOAD) : ALIGN(8)
  {
    _wiphone_doom_ext_bss_start = ABSOLUTE(.);
    *(.bss.*audio_local)
    *src/doom/engine/*.o(.dynsbss .sbss .sbss.* .scommon .bss .bss.* COMMON)
    . = ALIGN(8);
    _wiphone_doom_ext_bss_end = ABSOLUTE(.);
  }
  ASSERT(_wiphone_doom_ext_bss_end < 0x3FC00000,
         "WiPhone Doom external BSS exceeds mapped PSRAM")
}
