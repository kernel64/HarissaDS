# Changelog

## 0.1.1 (2026-12-09)

- White rectangles over pictures and text in games that draw their screens with many small 3D
  textures (Aliens: Infestation's dialogue portraits and text): the GPU's texture cache ran out
  of room and drew those polygons without their texture. The cache is larger, and a frame whose
  textures do not all fit is now drawn by the software renderer instead of in white.
- The emulator starts at once with big zipped games in the `roms` folder (the game list read
  every zip whole: about 17 seconds of black screen with a few large zips).
- Zipped games over 128 MB (Pokemon Black / White 2, Pokemon Black / White, Inazuma Eleven...)
  would not start ("Cannot load this ROM"): the zip and the unpacked game did not fit in memory
  together. They are now unpacked once to `romcache` on the hard disk and read from there; the
  game list reads only the icon and title of a zipped game instead of unpacking all of it.
- The statistics display (FPS, CPU) is off by default in release builds.

## 0.1.0-dev (2026-12-07)

The first development build.

- ARM9 and ARM7 interpreters with a recompiler to PowerPC, checked against the interpreter
  instruction by instruction.
- 2D engines on the Xbox 360's GPU; 3D drawn on the GPU in an exact mode that matches the
  software renderer pixel for pixel (anti-aliasing, edge marking, fog, translucency), with a
  software renderer for the frames that need the picture in the DS's memory.
- Sound, saves (EEPROM, FLASH, FRAM detected per game), real-time clock, touch screen,
  microphone, lid, Rumble Pak, a Wi-Fi chip that answers games looking for a partner.
- Built-in BIOS: no BIOS dump is needed (a `bios7.bin` alone opens dumps whose secure area is
  still encrypted).
- Front end: game list with box art, 8 languages, save states with previews, rewind, cheats,
  screen layouts and filters, high-resolution 3D, controls per game, update check and install.
