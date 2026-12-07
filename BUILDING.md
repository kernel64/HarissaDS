# Building HarissaDS

## Xbox 360 (the emulator)

Needs Visual Studio 2010 and the Xbox 360 SDK (XDK).

1. Open `platform/xbox360/harissads.sln`.
2. Choose the `Release | Xbox 360` configuration and build.
3. The program is `platform/xbox360/Release/harissads.xex`. A release names it `default.xex`
   inside a `HarissaDS` folder (dashboards look for that name, and the built-in updater only
   replaces `default.xex`).

The core (`core/`) is portable C++ that also compiles with Visual Studio 2010's compiler: no
`enum class`, range-for, `constexpr`, `<thread>` / `<atomic>`, brace initialisation or
`= default` there.

## PC test program (`hdstest`)

The same core builds on Windows and Linux as a headless runner with the unit tests:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
build/hdstest --unit
build/hdstest --run game.nds --frames 600 --out frames/   # --hle-bios: the built-in BIOS
```

`hdstest --help` lists the modes; `--run`'s options (traces, frame dumps, save states, scripted
input) are read in `platform/host/hds_run.cpp`.
A big-endian PowerPC build (`cmake/toolchain-ppc64be.cmake`, run under QEMU) checks the core
on the console's byte order.

## Generated files

These are committed; regenerate them after changing their sources (Python 3, Pillow):

| File | Generator | Source |
|---|---|---|
| `platform/xbox360/xb_lang_data.h` | `tools/gen_lang.py` | `platform/xbox360/lang/strings.tsv` (menu texts in 8 languages) |
| `platform/xbox360/xb_ui_atlas.h` | `tools/gen_ui_atlas.py` | the fonts in `third_party/` (Noto Sans JP: fetched, see the script) |
| `platform/xbox360/xb_flags.h` | `tools/gen_flags.py` | drawn by the script |
| `core/ds/hds_hle_bios_img.cpp` | `tools/gen_hle_bios.py` | `tools/hlebios/*.s` (needs `arm-none-eabi-as`) |
| `platform/xbox360/xb_gpu2d_kernel.h`, `xb_gpu3d_kernel.h` | `tools/gen_g2d_kernel.py` | `core/ds/hds_g2d_kernel.hlsl`, `core/ds/hds_gx_span_kernel.hlsl` (the shaders' shared code) |

After a change of menu text: `gen_lang.py` (it says which characters the atlas lacks), then
`gen_ui_atlas.py`, then `gen_lang.py` again.
