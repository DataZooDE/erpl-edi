# Bundled fonts (ADR 0007 decision 6)

All fonts are licensed under the SIL Open Font License 1.1; the licence texts are in `rust/THIRD_PARTY_NOTICES`.
They are compiled into the library with `include_bytes!` (no system fonts are ever loaded). Downloaded 2026-12-15.

| File in this directory | Font, version | Source | SHA-256 of the font file |
|---|---|---|---|
| NotoSans-Regular.ttf | Noto Sans Regular 2.015 | https://github.com/notofonts/latin-greek-cyrillic/releases/download/NotoSans-v2.015/NotoSans-v2.015.zip (`NotoSans/full/ttf`), archive sha256 0c34df072a3fa7efbb7cbf34950e1f971a4447cffe365d3a359e2d4089b958f5 | f5f552c8c5edb61fe6efb824baf4d4de47b1a8689ab4925ff43f7bd6a4ebece5 |
| NotoSans-Bold.ttf | Noto Sans Bold 2.015 | same archive | 3a08a47daa00cade516425c15c57615aef2fd418ec9811a7b9f465088f92cc05 |
| NotoSansArabic-Regular.ttf | Noto Sans Arabic Regular 2.013 | https://github.com/notofonts/arabic/releases/download/NotoSansArabic-v2.013/NotoSansArabic-v2.013.zip (`full/ttf`), archive sha256 1301aceaea84c501cf2e6dcfb3182e2328c8eae5725817fcb239672bda7154f1 | 7ed3fe069312aceac454f17cf613a30f95271d6ed7ce58005ed4d016bd3823d7 |
| NotoEmoji-wght.ttf | Noto Emoji (monochrome, variable wght) | https://github.com/google/fonts/raw/main/ofl/notoemoji/NotoEmoji%5Bwght%5D.ttf at google/fonts 99c71a05dd6b9e1224bd42d3ecef52ad91f72f65 | de6c18832938afc99caf132b39d6a30a19bac7f2e812e28db2535b4608d27551 |
| NotoSansCJKsc-Regular.otf.zst | Noto Sans CJK SC Regular 2.004 (Sans2.004), zstd-compressed | https://github.com/notofonts/noto-cjk/releases/download/Sans2.004/08_NotoSansCJKsc.zip, archive sha256 a927e56f53bd6c3b920bc139c0b94aa36c7d9ad0cf009b159437a1a003581140 | decompressed: 2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b (16,437,364 bytes); .zst file: 8104f5402e6de1c6a38d39d9677e5ad7aac76f8ae2b966b9b43c98495c80bef7 (11,902,473 bytes) |

The CJK font is stored compressed with `zstd --ultra -22` (zstd 1.5.x) and decoded once, lazily, with the pure-Rust
`ruzstd` decoder, only when the pre-check finds a character none of the other fonts cover. A unit test checks the
SHA-256 of the decoded bytes.

Compression measured on this machine (2026-12-16): xz -9e 10,723,896 bytes, decode with lzma-rs 0.3 about 0.85 s;
zstd -22 11,902,473 bytes, decode with ruzstd 0.9 about 0.13-0.16 s. zstd was chosen: 1.2 MB more for a 6x faster
first CJK render.

Reproduce: `zstd --ultra -22 NotoSansCJKsc-Regular.otf -o NotoSansCJKsc-Regular.otf.zst`; check with
`zstd -dc NotoSansCJKsc-Regular.otf.zst | sha256sum`.
