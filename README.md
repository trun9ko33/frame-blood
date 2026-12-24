# frame-blood

Clean-room live wallpaper engine written in [Blood](https://github.com/anomalyco/blood) (`v0.0.20`), architected as a high-performance, zero-bloat port of [`aliumutidiz/frame-rust`](https://github.com/aliumutidiz/frame-rust) (`v3.0.0`).

## License & Clean-Room Posture

- Licensed under the **GNU General Public License v3.0 (`GPL-3.0-only`)** — see [`LICENSE`](LICENSE).
- Third-party attributions and clean-room notes — see [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt).
- Contains zero proprietary Wallpaper Engine shaders/assets, zero Live2D Cubism SDK binaries, and zero Steam binaries.

## Workspace Layout

```text
frame-blood/
├── workspace.blood       # Blood workspace manifest (11 packages + 3 apps)
├── pkg/
│   ├── core/             # Zero-copy binary readers, arenas, hashes, PRNG, SIMD math, shared types
│   ├── pkg/              # .pkg archive index, pure-Blood LZ4/DXT1/DXT3/DXT5, .tex & .mdl parsers
│   ├── scene/            # Zero-copy JSONC lexer, project.json/scene.json/material/config parsers
│   ├── shader/           # Direct GLSL -> HLSL (SM 5.1/6.0) transpiler, FBHL cache, built-in manifest
│   ├── script/           # Register-bytecode SceneScript VM + Howard Hinnant Intl date formatting
│   ├── render/           # SoA/SIMD particles, 21-bone puppet skinning, Live2D .moc3, software rasterizer
│   ├── audio/            # 2048-pt SIMD Radix-2 FFT spectrum analyzer, sound scheduler, SMTC state
│   ├── video/            # Scaling/pacing, clone-mode sharing, stall watchdog, yt-dlp arg builder
│   ├── web/              # Diffed property/audio/media bridge serializers, FPS cap, click routing
│   ├── desktop/          # Multi-monitor topology, pause rules, playlists, hotkeys, worker handoff
│   └── ui/               # 5-lang i18n, accent theme, thumb cache, 500+ library, 7-screen DrawCmd planner
├── apps/
│   ├── cli/              # frame-blood-tools CLI (parity with frame-tools)
│   ├── worker/           # frame-blood-worker wallpaper host & simulation loop
│   └── manager/          # frame-blood-ui native manager, tray daemon, & worker supervisor
├── dist/linux-x64/       # Stripped Linux x86-64 release binaries (--opt 3 --lto thin)
└── bench/
    └── fixtures/         # Deterministic multi-scale benchmark & parser validation fixtures
```

## Build & Test

Check, lint, and test the workspace:

```sh
blood check
blood lint
blood test --release
```

Build the three stripped Linux release binaries (`--opt 3 --lto thin`):

```sh
mkdir -p dist/linux-x64
blood build cli.main --opt 3 --lto thin -o dist/linux-x64/frame-blood-tools
blood build worker.main --opt 3 --lto thin -o dist/linux-x64/frame-blood-worker
blood build manager.main --opt 3 --lto thin -o dist/linux-x64/frame-blood-ui
```

Measured Linux x86-64 release sizes (`--opt 3 --lto thin`, stripped):

| Binary | Size |
|---|---|
| `dist/linux-x64/frame-blood-tools` | 999 KiB (1,022,568 B) |
| `dist/linux-x64/frame-blood-worker` | 594 KiB (607,720 B) |
| `dist/linux-x64/frame-blood-ui` | 268 KiB (273,464 B) |
| **Total** | **1.82 MiB (1,903,752 B)** |

## CLI Usage

### `frame-blood-tools`

```sh
frame-blood-tools list-library <dir-or-library.json>
frame-blood-tools pkg-extract <scene.pkg> <out_dir>
frame-blood-tools tex-to-png <file.tex> <out_dir>
frame-blood-tools scene-dump <scene_dir>
frame-blood-tools transpile-shader <vert_or_frag> [--include-dir <dir>] [--combo K=V] [--out <hlsl>]
frame-blood-tools run-script <file.js> [--ticks N] [--dt F]
frame-blood-tools render-scene <scene_dir> --out <frame.png> [--size WxH] [--time T]
frame-blood-tools render-live2d <model.moc3> --out <frame.png> [--size WxH] [--time T]
frame-blood-tools compare <ref.png> <cand.png> [--diff-out <diff.png>]
frame-blood-tools bench-info | --version | --help
```

### `frame-blood-worker`

```sh
frame-blood-worker <wallpaper_id_or_path> \
  [--fps <N>] [--no-pause] [--no-tray] [--seconds <N>] \
  [--presentation flip|blt] [--ready-event <name>] \
  [--headless-out <png>] [--size <WxH>]
```

### `frame-blood-ui`

Double-click **`frame-blood-ui.exe`** on Windows 10/11 to launch the **native interactive GPU manager UI** (Direct2D + DirectWrite + WIC + WinHTTP, zero WebView2):
- **Library**: auto-scans Steam Wallpaper Engine (`libraryfolders.vdf` + `431960`), `%LOCALAPPDATA%\frame-blood\downloads`, and `%APPDATA%\frame-blood\library.json`; drag & drop files/folders or use `+ Add File` / `+ Add Folder`. Single-click selects, double-click applies immediately.
- **Inspector**: Apply, **Try 60s** (auto-rollback), Stop, live sliders (`Brightness`, `Contrast`, `Saturation`, `Hue`, `Gamma`, `Speed`, `Volume`), `Mute`, `Flip H`, `Flip V`, `Reset`, alignment (`Fill`/`Fit`/`Stretch`/`Center`), `Open Folder`, `Remove`.
- **Discover / Now Playing / Displays / Settings**: live HTTPS catalog fetch (`Wallhaven`, `NASA`, `Wikimedia`), animated preview, multi-monitor `Per-Display`/`Clone`/`Span`, pause rules, AV-safe autostart, static wallpaper sync, hide desktop icons, 6 languages (`EN`/`VI`/`TR`/`ES`/`AR`/`ZH`).
- **Tray & Hotkeys**: closing the window hides to the system tray and frees GPU bitmaps (`< 3–5 MiB`); `Ctrl+Alt+P` pause, `Ctrl+Alt+M` mute, `Ctrl+Alt+N` next wallpaper.

Headless / smoke flags are preserved:

```sh
frame-blood-ui \
  [--library <library.json>] [--lang <en|tr|es|ar|zh-CN>] \
  [--dump-layout <library|discover|now-playing|displays|settings|inspector|setup>] \
  [--headless-ticks <N>] [--select <idx>] [--close-to-tray] [--gui-smoke]
```

## Regenerating Fixtures

```sh
python3 bench/fixtures/generate_fixtures.py
```
