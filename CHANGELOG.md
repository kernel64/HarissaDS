# Changelog

## 0.2.0 (2026-12-20)

- Wireless multiplayer over the local network: **Settings > DS console > Wireless**. Two copies of
  HarissaDS stand for two DS consoles. Tested over a network cable between an Xbox 360 and the PC
  test version, with New Super Mario Bros. (Mario vs. Luigi) and Mario Kart DS; two Xbox 360
  consoles together have not been tried yet. It should normally work over Wi-Fi too, but that is
  not well tested: the Wi-Fi of the console used for the tests is unreliable. A cable is
  recommended.
- Games kept their progress only in save states (issue #5): the game's own save was written to
  `saves`, but not read back at the next start, and the game could then write an empty one over
  it. It is read now. A `.sav` copied from another emulator or a flash cartridge is accepted too,
  and a save is written to a new file that replaces the old one only once it is complete.
- Cheats (issue #8): besides `cheats\<GAME CODE>.txt`, a text file named like the ROM works
  (also `.cht`, a doubled `.txt.txt`, and a folder named `cheat`). A message at the game's start
  says how many cheats are on, and the Cheats page gives the exact file name to use.
- Sound (issue #7): when a scene ran a little below full speed, its sound was played slower and
  lower, then came back. The sound is now stretched with its pitch kept.
- Games that change their palettes in the middle of the picture, such as the water line of Sonic
  Rush's Water Palace (issue #4), no longer fall back to the slow software renderer: that level
  ran at about 37 FPS on its title card and runs at full speed now.
- 3D scenes with many translucent layers could lose their 3D picture for single frames (seen in
  the same level). They are drawn completely now.
- The console could freeze for good, rarely, in 3D scenes with smoothed edges and translucent
  objects (seen in New Super Mario Bros.'s menu). The graphics work that stopped the GPU is done
  another way: the scene was replayed more than 2000 times without a freeze.
- Crowded 3D scenes take less GPU time: the slowest start grid measured in Mario Kart DS (8 karts)
  went from 23 to 18 ms a picture.
- No more torn pictures while a screen scrolls (seen in Sonic Rush: the lower part of the picture
  came from the next one). While a game holds full speed, its pictures now change between two
  refreshes of the TV. Below full speed, in fast forward and on a 50 Hz display they are shown at
  once as before, because waiting could halve the speed. `vsync=0` in `harissads.ini` turns it off.
- **Settings > Emulation > Timing**: "Fast" is now called "Recommended mode" and "Exact" says that it
  can be slow. Only the names changed.
- Two new screen layouts, "Top screen only" and "Bottom screen only" (issue #6).
- The log file is written in the background: on a slow USB stick, the line written every second
  could hold the game back.
- Real microphone input (issue #1): the Kinect (through its own audio pipeline, with echo
  cancellation so the TV's sound is not heard as you), headsets, and USB or wireless karaoke
  microphones can be the DS's microphone, for games you blow or speak into. **Settings > Sound >
  Microphone**: source (button only, Kinect, headset, USB microphone, automatic), gain, noise
  gate, a level meter, and an activation mode where the game hears you only while a Talk button
  is held (bind it in Settings > Controls). Off by default; the blow button stays. Devices can
  be plugged in or out during a game. Sound is captured only during a game with a source chosen
  (or while the settings page shows its level), goes only to the game and is never sent over the
  network. Automatic takes a headset, else a USB microphone, else the Kinect. Tested with a
  Kinect and a USB headset on dashboard 2.0.17559; the Xbox 360 headset has not been tried (none
  here).
- The microphone's system libraries are in a separate module, loaded only when a microphone
  source is chosen (it is written next to the program as `harissads_mic.xex`). If a console's
  dashboard is too old for it, a message says that the microphone is not available and
  everything else works as usual.
- Blow detection (same page, on by default): a Kinect hears a blow far more quietly than a DS
  does, so the emulator recognises it and gives the game the sound it expects.
- The blow button now sounds like breath on a DS microphone instead of plain noise: it inflates
  the balloons of Mario Kart DS's Balloon Battle, which ignored it before.
- Screen effects over any filter (issue #3): **Settings > Picture** now has a "Screen effect"
  row (off, scanlines, LCD grid) next to "Screen filter" (sharp pixels, smooth, sharp smooth,
  xBR), so scanlines can be drawn over the smooth picture, as in Harissa64. A settings file
  with the old "LCD grid" or "Scanlines" filter keeps its look (sharp pixels with that effect).

- This version was tested on one console only, with dashboard 2.0.17559.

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
