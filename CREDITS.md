# Credits

## Documentation

- **GBATEK** by Martin Korth: the primary hardware reference (memory map, I/O registers,
  cartridge protocol, 2D/3D engines, sound, BIOS functions, CRC-16).
- ARM Architecture Reference Manual (ARMv4T / ARMv5TE), ARM946E-S and ARM7TDMI technical
  reference manuals: CPU behaviour and timings.

## Emulators studied, not copied

HarissaDS is GPL-2.0-only. The projects below were or will be read to understand the hardware;
no code is copied from them. A similarity audit (as in HarissaDC) is run against them before
each release.

| Project | Licence | Use |
|---|---|---|
| melonDS (Arisotura and contributors) | GPL-3.0-or-later | study; run unmodified as an external reference oracle (separate tool, not part of this repository). The ARM9 cache timing model (protection unit map, cached fetch / data costs) follows its `CP15.cpp` behaviour, reimplemented from that study (`core/arm/hds_cp15.cpp`, `core/ds/hds_bus.cpp`). The threaded 3D rasterizer (scanline order with the final pass one line behind, a start signal, a per-line count the 2D side waits on, a wait for the end before the next frame) follows the shape of its `GPU3D_Soft.cpp` render thread, reimplemented (`core/ds/hds_gx_raster.cpp`, `core/ds/hds_gpu3d.cpp`) |
| Arisotura's melonDS blog posts on the 3D rasterizer | articles | study |
| NooDS (Hydr8gon) | GPL-3.0 | study |
| DeSmuME | GPL-2.0-or-later | study |
| Research by StrikerX3 on DS 3D rendering | articles | study |
| StrikerX3's nds-interp (Ivan Roberto de Oliveira) | MIT | the polygon edge slope model is ported in `core/ds/hds_gx_raster.cpp` (see THIRD_PARTY.md); its hardware line captures are checked by `hdstest --gx-hwdata interp` |
| StrikerX3's nds-attrinterp and nds-aa | no licence stated | documentation and data only (fill rules, attribute interpolation, anti-aliasing gradients); no code taken |
| Jakly's polyrastertest | MIT | hardware-recorded rasterization data, read from the release ROM by `hdstest --gx-hwdata polyraster`; its comments document the fill-rule quirks we follow |

## Our own projects

Generic pieces come from the author's other emulators (same author):

- **Harissa64 V2** (N64, Xbox 360): common helpers, unit-test harness, PowerPC encoder and
  its GNU-as-checked test generator, zip reader, PNG decoder/writer, build scripts.
- **HarissaCube** (GameCube, Xbox 360): the project template these were taken from, Xbox 360
  project layout; the menu glyph atlas generator, Arabic shaping and right-to-left drawing, box art
  downloads (`xb_art`, `xb_net`).
- **HarissaDC** (Dreamcast, Xbox 360) and **Harissa64 V2**: the front end's layout and look (games list
  with its card, settings pages, in-game menu, About, language list with flags: `xb_menu`,
  `tools/gen_flags.py`), so the three emulators look and work alike.
- **HarissaDC**: the HTTPS layer (`xb_net`, BearSSL) and the update check / installer (`xb_update`).
- **HarissaDC** (Dreamcast, Xbox 360): licence text, render-test method (planned).

## Data services

- **GameTDB** (gametdb.com): box art downloaded by the player from art.gametdb.com and credited in
  the games list ("Covers: GameTDB").
