# Changelog

## 0.1.0-dev (not released yet)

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
