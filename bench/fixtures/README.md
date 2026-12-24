# Deterministic Benchmark & Validation Fixtures

Generated purely from clean-room format specs and math by [`generate_fixtures.py`](generate_fixtures.py) (zero external dependencies, fixed seed `0xF8A3_B100_D202_6001`). Contains no Wallpaper Engine, Steam, or Live2D SDK assets.

Regenerate anytime:

```sh
python3 bench/fixtures/generate_fixtures.py
```

## Fixture Inventory (`data/`)

| Path | Format / Scale | Notes |
| --- | --- | --- |
| `sample.pkg` | `PKGV0002`, 69 entries, ~5.3 MB | Scene JSONC, project JSON, puppet `.mdl`, materials, `.tex` assets, backslash path normalization test, all 27 shader pairs + headers |
| `tex/rgba8888_256.tex` | `TEXV0005` / `TEXB0003`, RGBA8888, 3 mips | Uncompressed 256×256 + mip chain |
| `tex/rgba8888_1024.tex` | `TEXV0005` / `TEXB0003`, RGBA8888 | Uncompressed 1024×1024 (~4.19 MB) |
| `tex/rgba8888_lz4_2048.tex` | `TEXV0005` / `TEXB0003`, RGBA8888 + LZ4 | 2048×2048 raw LZ4 block decompression (16 MB unpacked) |
| `tex/rg88_256.tex` | `TEXV0005` / `TEXB0003`, RG88 | 2-channel 256×256 |
| `tex/dxt1_256.tex` | `TEXV0005` / `TEXB0003`, DXT1/BC1, 2 mips | Block-compressed opaque color |
| `tex/dxt3_256.tex` | `TEXV0005` / `TEXB0003`, DXT3/BC2 | Explicit 4-bit alpha |
| `tex/dxt5_lz4_texb3_256.tex` | `TEXV0005` / `TEXB0003`, DXT5/BC3 + LZ4, 2 mips | Interpolated alpha + LZ4 |
| `tex/dxt5_lz4_texb4_256.tex` | `TEXV0005` / `TEXB0004`, DXT5/BC3 + LZ4, 2 mips | `is_video_mp4=0` path |
| `tex/spritesheet_16f_1024.tex` | `TEXB0003` + `TEXS0003`, RGBA8888 + LZ4 | 16-frame 4×4 atlas (1024×1024) |
| `tex/spritesheet_16f_2048.tex` | `TEXB0003` + `TEXS0003`, DXT5/BC3 + LZ4 | 16-frame 4×4 atlas (2048×2048) |
| `sample.mdl` | `MDLV0019` + `MDLS0002` + `MDAT0001` + `MDLA0005` | 21-bone puppet skeleton with `default_local_poses`, 4,096-vertex skinned submesh (`0x0180_000f`), channelmap overlay (`submesh_kind=2`, `0x0080_0021`), 3 attachments, 2 animation clips with extra blend-channel tracks |
| `scene/scene.json` | JSONC (BOM, `//`, `/* */`, trailing commas) | 32 layers (13 image/model, 11 particle, 4 shadow lights, 2 text, 2 sound), 27 effects, 6 SceneScript bindings, SSAO block, comment-like string literal preservation test |
| `scene/project.json` | JSON | 4 user properties (color, bool, slider, combo) |
| `shaders/` | 27 GLSL `.vert`/`.frag` pairs + 2 `.h` + `manifest.json` | `#include`, `// [COMBO]`, puppet skinning, channelmaps, lighting, shadow, SSAO, post-effects |
| `live2d/` | Clean-room Cubism 4.2 LE `.moc3` + `.model3.json` + `.physics3.json` | 137-entry `SectionOffsetTable` (64-byte aligned, exact public spec order), 2 parts, 1 warp + 1 rotation deformer, 4 artmeshes, 6 standard parameters |
| `scripts/` | 5 SceneScript `.js` files | `Intl.DateTimeFormat` clock, 64-band audio bars, spring physics, color/transform oscillation |
| `audio/sine_peaks_48k_stereo_10s.f32` | 48 kHz stereo `f32le` PCM (10 s = 480,000 frames) | L: 60/440/2000 Hz, R: 110/880/4000 Hz + `metadata.json` |
| `ui/library_500.json` | JSON | 500 library entries across types/sources/tags/resolutions for O(1) filter/sort/cache benchmarks |
