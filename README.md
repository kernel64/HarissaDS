# HarissaDS

A Nintendo DS emulator for the Xbox 360 (RGH / JTAG consoles), written from scratch with
accuracy first.

HarissaDS is in **early development**. The emulation is checked frame by frame against a
reference emulator, and the 3D is drawn on the Xbox 360's GPU in an exact mode that matches
the DS pixel for pixel. Many games run at full speed; some heavy scenes are still slower.
Your reports are what will decide what gets fixed first.

## Download

Builds are published on the [Releases](https://github.com/kernel64/HarissaDS/releases) page:
the zip holds the `HarissaDS` folder to copy to the console. HarissaDS also checks for a newer
release when it starts (with a network connection) and can install it for you.

## What you need

- An Xbox 360 that runs unsigned code (RGH or JTAG) with a homebrew launcher (Aurora,
  FreeStyle Dash, XeXMenu...).
- Your own DS games, dumped from your cartridges (`.nds`, or one `.nds` per `.zip`).
- The BIOS dumps of your own DS (recommended, see below).

## BIOS

**Recommended:** put the BIOS dumps of your own DS in `HarissaDS\bios` (`bios9.bin`, `bios7.bin`,
`firmware.bin`). The real BIOS then starts games just like the console, and every cartridge dump
works, including those whose secure area is still encrypted.

**Without a BIOS:** HarissaDS can also run games with its built-in BIOS, but only dumps whose
secure area is **not encrypted** (decrypted dumps). An encrypted dump needs at least `bios7.bin`.

## Installation

1. Extract the zip. You get a `HarissaDS` folder with `default.xex` and an empty `roms` folder.
2. Copy the whole `HarissaDS` folder to the console, for example to
   `Hdd:\Emulators\HarissaDS` (with FTP or a USB stick).
3. Put your games in `HarissaDS\roms`. File names: at most 42 characters (a limit of the Xbox
   360's file system: a longer name does not copy). A zipped game over 128 MB is unpacked once
   to `HarissaDS\romcache` on its first start (it needs that much free space); a `.nds` file
   starts at once.
4. Put the BIOS dumps of your own DS in `HarissaDS\bios` (recommended).
5. Launch `default.xex` from your launcher.

On the first start, choose your language (English, Arabic, French, German, Italian, Spanish,
Portuguese or Japanese). The game list then shows your games with their icons, and their box
art (from [GameTDB](https://www.gametdb.com)) when the console has a network connection.

## Controls

**Game list**: A play, LB / RB page, Y settings, X about, BACK quit.

**In game** (all of them can be changed in **Settings > Controls**, for every game or one game):

| Xbox 360 | DS |
|---|---|
| A, B, X, Y | B, A, Y, X (by position; "by label" in the settings) |
| LB, RB | L, R |
| START | START |
| LT | SELECT |
| D-pad or left stick | D-pad |
| Right stick + RT | Stylus: move the cursor, touch with RT |
| Right stick click (held) | Microphone (blowing) |

| Buttons | Action |
|---|---|
| BACK | Menu (resume, save / load state with previews, state slot, cheats, lid, settings, reset, game list, quit) |
| BACK + RB / BACK + LB | Quick save / quick load |
| BACK + RT | Swap the screens |
| BACK + LT | Next screen layout |
| BACK + X (held) | Rewind (turn it on in the settings) |
| BACK + Y | Screenshot (`HarissaDS\screenshots\<Game Name> (<GAME CODE>)\`) |
| BACK + A / BACK + B | Pause / one frame |
| BACK + D-pad up | Close / open the lid |
| Left stick click | Fast forward |

## Features

- Both screens on the TV in several layouts (stacked, side by side, one screen large, book), or
  one screen only, as large as the TV allows ("Swap the screens" then shows the other one).
- Screen filters (sharp, smooth, sharp smooth, xBR), each with an optional scanline or LCD grid
  effect, DS colours, LCD ghosting for the games that flicker on purpose, optional
  high-resolution 3D (2x).
- Save states with previews, an automatic state when leaving a game, rewind.
- Optional frame skip for the scenes that run below full speed (**Settings > Emulation**, off by default).
- Saves detected per game (EEPROM, FLASH, FRAM), in `HarissaDS\saves\<Game Name> (<GAME CODE>)\<GAME CODE>.sav`. A raw
  `.sav` from another emulator or a flash cartridge can be copied to `HarissaDS\saves` as `<GAME CODE>.sav`: it goes to its
  game's folder by itself, and the save that was there is kept in `old`. Save states and screenshots have one folder per game too.
  A folder may be renamed as long as the code in brackets stays at its end.
- Cheats: Action Replay codes (`XXXXXXXX YYYYYYYY` lines, a name above each group) in
  `HarissaDS\cheats\<GAME CODE>.txt` or in a text file named like the ROM
  (`My Game (USA).nds` -> `My Game (USA).txt`). The game list shows each game's code. A message at
  the game's start says how many are on; turn each one on or off in the in-game menu.
- Rumble Pak.
- Interface in 8 languages, box art, update check.
- A real microphone (Kinect, headset, or a USB / wireless karaoke microphone) as the DS
  microphone: **Settings > Sound > Microphone** (source, gain, noise gate, blow detection, a level meter, and an
  optional Talk button that must be held for the game to hear you). Off by default: the button
  above blows into the microphone either way. Sound is only captured during a game with a source
  chosen (or while the Microphone settings page shows its level) and goes only to the game (the diagnostic ini options `mictest=` / `micrec=` write it
  to a file on the console's disk), never over the network. Tested with a
  Kinect and a USB headset on dashboard 2.0.17559; the Xbox 360 headset has not been tried. On a dashboard
  that cannot run it, a message says the microphone is not available and the rest works as usual.

## Tested games

Mario Kart DS, New Super Mario Bros., Super Mario 64 DS, Animal Crossing: Wild World,
Call of Duty: Black Ops, Castlevania: Dawn of Sorrow, Grand Theft Auto: Chinatown Wars,
The Legend of Zelda: Phantom Hourglass and Spirit Tracks, Mario & Luigi: Partners in Time,
Mario Party DS, Mario vs. Donkey Kong: Mini-Land Mayhem, Plants vs. Zombies, Pokémon Platinum,
HeartGold, SoulSilver, Black 2 and White 2, Sonic Rush, Yoshi's Island DS: all start and run
without crashing in our tests (an hour of play each is not tested yet: please report what you find).

## Known limits

- Scenes that copy the 3D picture back into the DS's video memory (some cutscenes of Zelda:
  Spirit Tracks and Pokémon Black 2 / White 2) run below full speed.
- Wireless multiplayer works over the local network between two copies of HarissaDS (new, tested
  with two games over a cable). It should normally work over Wi-Fi too, but that is not well
  tested. Download Play has not been tested.
- DSi mode and GBA cartridges are not emulated (the GBA slot holds a Rumble Pak).

## Building

See [BUILDING.md](BUILDING.md).

## Licence

GPL-2.0-only, see [LICENSE](LICENSE). Third-party components: [THIRD_PARTY.md](THIRD_PARTY.md).
Credits: [CREDITS.md](CREDITS.md).

HarissaDS contains no Nintendo code or data. Play only games you own.
