# Changelog

## 0.3.0 (2026-12-31)

- Saves (issues #19 and #20): on USB drives formatted as FAT32, 0.2.0 could not put the new save file in the place of the
  old one. The game's own save was lost and one more file was left in `saves` every two seconds, until the folder
  slowed every game down (also reported in #15 and #16). The save file is now written in place, with a second copy kept
  until it is complete. Saves left by 0.2.0 under another name (`AYGP.new` for example) are found and used again when
  their game starts; if several different ones exist, the others are kept in the `old` folder of that game. Thanks to elliottjonestw, who found the cause.
- One folder per game (issue #13): `saves`, `states` and `screenshots` now hold a folder for each game, for example
  `states\Mario Kart DS (AMCP)\AMCP_1.hds`. The files of older versions are moved there by themselves at the first start; those of a
  game that is not in the games list stay where they are and still work when it comes back. Nothing is overwritten: when both places have a file, the one
  used by the older version is taken and the other is kept in the game's `old` folder. After going back to 0.2.0, copy the files
  you need out of their folders, since 0.2.0 does not look there.
- The files HarissaDS makes for itself are no longer beside `default.xex`: settings, controls, shader cache, microphone module and
  the previous version (`default_previous.xex`) are in `system`, and the log is `logs\harissads.log`. `harissads.ini`, which is yours, does not move.
- The DS clock follows the console's date and time (issue #21). **Settings > DS console > Date and time** can put it back to
  2000-01-01 as before. Thanks to CAscalhowhyn for the proposal.
- New Super Mario Bros.: the route and the panel of the world map were missing on the bottom screen (issue #15). Small
  video memory banks now also appear at their mirror addresses, as on the DS; other games can profit from it. A save state
  made on the map before this version shows damaged tiles until the map is loaded again.
- Cheats (issues #8 and #12): RetroArch's `.cht` files and melonDS's `.mch` files are read, besides the simple text files and
  DeSmuME's `.dct`. Several codes on one line are all read (only the first was), and so are text files saved as "Unicode" by Notepad.
  Lists of thousands of cheats fit. RetroArch's lists come with every cheat off: turn on the ones you want in **BACK > Cheats**.
- Shadows cut into strips on the ground in The Legend of Zelda: Spirit Tracks and Phantom Hourglass (issue #17), with the normal and with
  the 2x 3D resolution. The 3D depth test "equal" now has the DS's margin; other games that lay shadows or marks on the ground can profit from it.
  The speed of these two games beside the water has not changed.
- Castlevania: Portrait of Ruin and Order of Ecclesia (issues #9 and #14): 2 to 7 FPS more in the slow scenes sent
  by a player (three of the four in Portrait of Ruin now run at 60). The busiest rooms of Order of Ecclesia's water map are still below full speed.
  Sprites that change in the middle of the picture no longer send the whole picture to the slow software renderer,
  and textures are no longer checked again at every picture when only their neighbours in video memory changed.
- **Settings > Picture > High-resolution 3D** applies when the menu closes, also in the middle of a game: no restart any more. The first change can
  take about 5 seconds, the next ones are immediate.
- Frame skip (issue #10): **Settings > Emulation > Frame skip**, off by default. With "1 at most" or "2 at most", pictures are left out only
  while a game runs late; the game itself and its sound stay complete. It suits scenes a little below full speed (Spirit Tracks beside the water:
  full speed with 4 to 9 pictures in 60 left out). Scenes where the console needs most of its time for the game's own code gain little, and scenes that
  use the DS's screen capture (3D on both screens) are never skipped. The statistics now show the pictures drawn (FPS) apart from the speed.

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
