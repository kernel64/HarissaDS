# Third-party components

| Component | Version | Licence | Where | Use |
|---|---|---|---|---|
| zlib | 1.3.1 (inflate only, `Z_SOLO`) | zlib | `third_party/zlib` (licence in `third_party/zlib/LICENSE`) | zipped ROMs, PNG decoding |
| Inter (Regular, SemiBold) | 4.x | SIL OFL 1.1 | `third_party/inter` (`OFL.txt`) | menu font (glyph atlas `platform/xbox360/xb_ui_atlas.h`, made by `tools/gen_ui_atlas.py`) |
| Noto Sans Arabic (Regular, SemiBold) | 2022 | SIL OFL 1.1 | `third_party/noto-arabic` (`OFL.txt`) | Arabic menu text (glyph atlas) |
| Noto Sans JP (Regular, Medium) | notofonts/noto-cjk SubsetOTF | SIL OFL 1.1 | `third_party/noto-jp` (`OFL.txt`; the .otf files are fetched, not in git) | Japanese menu text (glyph atlas) |
| BearSSL | 0.6 | MIT | `third_party/bearssl` (`LICENSE.txt`) | TLS for HTTPS on the console (update check and download, box art), in `platform/xbox360/xb_net.cpp` |
| nds-interp slope model (StrikerX3) | github.com/StrikerX3/nds-interp @ e3acde4 | MIT (notice below) | ported into `core/ds/hds_gx_raster.cpp` (slope set-up, span start / end) | 3D polygon edges |

Each component keeps its own licence file. Binary releases list them in
`THIRD_PARTY_NOTICES.txt`.

## nds-interp licence

```
MIT License

Copyright (c) 2021 Ivan Roberto de Oliveira

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```