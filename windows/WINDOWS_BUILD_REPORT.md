# `frame-blood` Windows x64 Build & REA PE32+ Audit Report

> **Toolchain**: `blood 0.0.20` (`--emit=ir --target x86_64-pc-windows-msvc`), `clang-18` (`-O3 -flto=thin -march=x86-64-v3`), `lld-link-18` (`/OPT:REF /OPT:SAFEICF /Brepro /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT`), `xwin 0.10.0` Windows 11 SDK `10.0.26100` (`NTDDI_WIN11_GE`).  
> **Audit Tools**: `morluto/rea` (`rea-agents` v7.2.0) + `llvm-objdump-18 -p` + PE32+ section/marker analyzer.  
> **Raw Evidence**: 26 `rea-fb-*.json` files + combined `pe-audit-summary.json` under [`windows/rea-pe-audit/`](rea-pe-audit/).  
> **Note**: Cross-compiled PE32+ executables were statically audited on Linux; live execution/GPU benchmarks must be run on Windows 10/11 using [`bench-windows.ps1`](bench-windows.ps1).

---

## 1. Artifacts & Size Comparison vs `frame-rust` v3.0.0

| Product | Binary | Subsystem | Bytes | Size | SHA-256 |
|---|---|---|---:|---:|---|
| **`frame-blood`** | `dist/windows-x64/frame-blood-tools.exe` | `CONSOLE` | **1,051,136** | **1.00 MiB** (1,026.5 KiB) | `0564dec77188ead531c9b190d5cd8914013b384d4a7f53653d929bc19eb8a6be` |
| **`frame-blood`** | `dist/windows-x64/frame-blood-worker.exe` | `WINDOWS` | **653,824** | **0.62 MiB** (638.5 KiB) | `88ad1023173689dc186677b97dadf651679bb4769ff4aa3088a72c15884576ad` |
| **`frame-blood`** | `dist/windows-x64/frame-blood-ui.exe` | `WINDOWS` | **293,888** | **0.28 MiB** (287.0 KiB) | `953eacf9df804dde83d5bc1dd971bb444e37884094bd85e525fd6aec5894ddf7` |
| **`frame-blood` Total** | **3 PE32+ executables** | — | **1,998,848** | **1.91 MiB** | See [`dist/windows-x64/SHA256SUMS.txt`](../dist/windows-x64/SHA256SUMS.txt) |
| `frame-rust` v3.0.0 | `frame-rust.exe` | `WINDOWS` | 6,287,360 | 6.00 MiB | `ea18d0b1a21a76cf87fcde59765232e273b2d96a3d021ebfbf854fde8e18c897` |
| `frame-rust` v3.0.0 | `bin/frame-tools.exe` | `CONSOLE` | 15,071,744 | 14.37 MiB | `e3f613472eb5114b91e7cbf864287fea1eefe9e496fdf6e301ad0ae30c0ce7e3` |
| `frame-rust` v3.0.0 | `bin/libmpv-2.dll` | `DLL` | 103,580,672 | 98.78 MiB | `cf0c240d16cb0c0761c700e9f1ba0a93f0722b77e2241b6521c1cd625665d069` |
| `frame-rust` Total | Unpacked portable bundle | — | 124,979,969 | 119.19 MiB | Zip archive: 53,525,245 B (51.05 MiB) |

### Footprint Reduction
- **UI manager (`frame-blood-ui.exe` vs `frame-rust.exe`)**: **293.9 KiB vs 6.00 MiB** (**21.4× smaller**, −95.3%)
- **CLI tool (`frame-blood-tools.exe` vs `frame-tools.exe`)**: **1.00 MiB vs 14.37 MiB** (**14.3× smaller**, −93.0%)
- **Worker vs `frame-tools.exe` + `libmpv-2.dll`**: **638.5 KiB vs 113.15 MiB** (**181.5× smaller**, −99.4%)
- **Complete unpacked Windows suite**: **1.91 MiB vs 119.19 MiB** (**62.5× smaller**, −98.4%)

---

## 2. PE32+ Section Breakdown & `.data` Zero-Bloat Check

| Binary | `.text` | `.rdata` | `.data` (raw / zero %) | `.pdata` | `.rsrc` | `.reloc` | Other |
|---|---:|---:|---:|---:|---:|---:|---:|
| **`frame-blood-tools.exe`** | 932,352 B | 105,984 B | **512 B** (93.36%*) | 7,680 B | 2,048 B | 512 B | `.tls` 1,024 B |
| **`frame-blood-worker.exe`** | 561,664 B | 79,360 B | **512 B** (84.96%*) | 6,656 B | 2,048 B | 1,024 B | `.tls` 1,024 B, `.retplne` 512 B |
| **`frame-blood-ui.exe`** | 235,008 B | 48,640 B | **512 B** (92.77%*) | 4,096 B | 2,048 B | 1,536 B | `.tls` 1,024 B |
| `frame-rust.exe` | 4,820,480 B | 1,339,392 B | 6,656 B | 61,952 B | 41,472 B | 15,872 B | — |
| `frame-tools.exe` | 12,233,216 B | 2,068,992 B | **565,248 B** (99.76% zeros!) | 158,720 B | 0 B | 44,032 B | — |
| `libmpv-2.dll` | 81,546,752 B | 20,424,704 B | 210,432 B (VSize 11.5 MiB) | 815,104 B | 274,432 B | 304,640 B | `.buildid`, `.eh_fram`, `.rodata`, `.tls` |

*\*512 B is the single minimum PE file-alignment sector (`FileAlignment = 0x200`). `frame-blood` eliminates **100%** of `frame-tools.exe`'s 565,248 B dead zero `.data` bloat (**1,104× smaller** `.data` on disk).*

---

## 3. REA v7.2.0 Hardening, Unwind, Entropy, Exports & Imports

| Metric | `frame-blood-tools.exe` | `frame-blood-worker.exe` | `frame-blood-ui.exe` | `frame-rust.exe` | `frame-tools.exe` |
|---|---:|---:|---:|---:|---:|
| File Entropy (bits/B) | 6.4816 | 6.5722 | 6.4716 | 6.6273 | 6.2891 |
| `.pdata` Functions | **635** (0 issues) | **523** (0 issues) | **331** (0 issues) | 5,160 | 13,197 |
| Overlay / Header Anomalies | None / 0 | None / 0 | None / 0 | None | None |
| `DllCharacteristics` | `0x8160` (`DYNAMICBASE`, `HIGHENTROPYVA`, `NXCOMPAT`, `TERMINAL_SERVER_AWARE`) | `0x8160` | `0x8160` | ASLR/HEVA/NX | ASLR/HEVA/NX |
| `guard_cf` / `authenticode` | disabled / disabled | disabled / disabled | disabled / disabled | disabled / disabled | disabled / disabled |
| Imported DLLs (REA) | **12** | **20** | **18** | 22 | 28 |
| Imported Functions (REA) | **100** | **182** | **179** | 285 | 312 |
| Duplicate Case-Mismatched DLLs | **0** | **0** | **0** | **2** (`kernel32`/`KERNEL32`, `advapi32`/`ADVAPI32`) | **2** (`kernel32`/`KERNEL32`, `advapi32`/`ADVAPI32`) |
| Exports | 0 | **3** (`fb_win_runtime_*`) | **3** (`fb_win_runtime_*`) | 0 | 0 (`libmpv-2.dll`: **206**, incl. Blu-ray JNI!) |
| Resources (`.rsrc`) | 2 (`RT_VERSION`, `RT_MANIFEST` UTF-8 + longPathAware) | 2 | 2 | 9 (7 icons + grp + ver) | 0 |
| `imphash` (MD5) | `1a0d5057ed80a50fd09235b73a650beb` | `e46708608024e9d7b3df5b88f3e8ddd6` | `bdfec0e710290a0f411c2f233c93f642` | — | — |

### Exact Imported DLL Lists (`llvm-objdump-18 -p`)
- **`frame-blood-tools.exe` (12 DLLs, pure CLI — zero GUI/media/HTTP deps):**  
  `KERNEL32.dll`, `api-ms-win-core-synch-l1-2-0.dll`, `bcrypt.dll`, `WS2_32.dll`, `VCRUNTIME140.dll`, 7 UCRT API sets (`runtime`, `environment`, `heap`, `stdio`, `string`, `math`, `locale`).
- **`frame-blood-worker.exe` (20 DLLs):**  
  All 12 above + `USER32.dll`, `SHELL32.dll`, `ole32.dll`, `ADVAPI32.dll`, `d3d12.dll`, `dxgi.dll`, `MFPlat.DLL`, `MFReadWrite.dll`.
- **`frame-blood-ui.exe` (18 DLLs):**  
  All 12 above (minus `bcrypt.dll`) + `USER32.dll`, `SHELL32.dll`, `ole32.dll`, `ADVAPI32.dll`, `d3d12.dll`, `dxgi.dll`, `WINHTTP.dll`.

### Bloat & Forbidden-Dependency Audit
All 3 binaries have **0** matches for: `libmpv`, `WebView2Loader`, `wgpu`, `naga`, `rquickjs`, `quickjs`, `rustls`, `mocari`, `tracing`, `serde`, `libbluray`, `Java_org_videolan`, `libavcodec`, `svtav1`, `libvpx`, `shaderc`, `SPIRV-Tools`, `gnutls`, `mbedtls`.
- *Note on `mpv_` (15 hits in `frame-blood-worker.exe`)*: strictly our own `fb_mpv_*` optional fallback wrapper symbols and `GetProcAddress` lookup strings (`mpv_create`, `mpv_initialize`, etc.) used only if a user manually drops `libmpv-2.dll` beside the worker. **Zero hard PE import of `libmpv-2.dll`.**
- *Note on `CreateCoreWebView2EnvironmentWithOptions` in `frame-blood-worker.exe`*: lazy `LoadLibraryW(L"WebView2Loader.dll")` strictly for Web wallpapers. **Zero hard PE import of `WebView2Loader.dll`.**
- *Note on `frame-blood-worker.exe` `.retplne` section*: 512 B metadata emitted by LLVM/LLD ThinLTO; benign and reported with 0 header anomalies by REA.
- *Note on `d3dcompiler_47.dll` / `dxcompiler.dll`*: also loaded lazily on demand by `d3d12_renderer.c` — zero hard imports.

---

## 4. Linked Windows x64 C23 Shims Verification (7/7 Shims, 117/117 Symbols)

All 7 C23 shims compiled cleanly under `clang-18 -std=c23 -O3 -march=x86-64-v3 -flto=thin -Wall -Wextra -Werror` and are retained under `/OPT:REF /OPT:SAFEICF` via [`windows/fb_win_runtime.c`](fb_win_runtime.c) (exported lookup table `fb_win_runtime_info`, `fb_win_runtime_get_shims`, `fb_win_runtime_find_shim`):

| C23 Shim | Symbols | `tools` | `worker` | `ui` |
|---|---:|:---:|:---:|:---:|
| `pkg/render/c/d3d12_renderer.c` | 17 | — | Yes | — |
| `pkg/audio/c/wasapi_smtc.c` | 20 | — | Yes | — |
| `pkg/video/c/video_win.c` | 15 | — | Yes | — |
| `pkg/web/c/webview2_win.c` | 9 | — | Yes | — |
| `pkg/desktop/c/desktop_win.c` | 39 | — | Yes | Yes |
| `pkg/ui/c/winhttp_win.c` | 9 | — | — | Yes |
| `pkg/ui/c/ui_win_host.c` | 8 | — | — | Yes |
| **Retained & verified in PE `.rdata`** | **117 unique** | **0** | **100 / 100** | **56 / 56** |

Verified missing symbols across `worker` + `ui`: **0 / 117**.

---

## 5. Deferred Wave 3+ Native Windows Runtime Wiring Notes

The C23 ABI layer is fully compiled, warning-free, and linked; the following items remain explicitly scoped for Wave 3+ on a live Windows 10/11 desktop host:
1. **Blood-to-C23 live dispatch**: wire `apps/worker/main.blood` and `apps/manager/main.blood` (on Windows targets) to call `fb_d3d12_*`, `fb_wasapi_*`, `fb_mf_player_*`, `fb_desktop_*`, `fb_ui_host_*`, and `fb_http_*` directly rather than headless software raster fallback.
2. **WebView2 (`pkg/web/c/webview2_win.c`)**: replace minimal COM vtable guard with official Microsoft `WebView2.h` SDK headers and implement async `ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler`.
3. **WinRT SMTC (`pkg/audio/c/wasapi_smtc.c`)**: implement async `IAsyncOperation` completion polling for `GlobalSystemMediaTransportControlsSessionManager::RequestAsync`.
4. **DXC SM 6.x (`pkg/render/c/d3d12_renderer.c`)**: wire `IDxcCompiler3` dispatch for `_6_` profiles (currently cleanly guarded to return `false` while SM 5.0/5.1 compiles via lazy `d3dcompiler_47.dll`).
5. **UI Host (`pkg/ui/c/ui_win_host.c`)**: bind retained `DrawCmd` PSO pipeline + full `IDWriteTextLayout` glyph shaping (currently clears back buffer and uses conservative width estimation).
6. **Release polish**: replace Blood's default `blood0.res` `VERSIONINFO` (`blood0.exe`) with per-binary `frame-blood` version info + `.ico`, add Authenticode signing (`-SignThumbprint` flag already wired in `build-windows.ps1`), and evaluate `/GUARD:CF` / `/CETCOMPAT` on MSVC/LLD 19+.

---

## 6. Windows 10/11 Build, Test & Benchmark Instructions

### Verify Cross-Built Checksums (PowerShell)
```powershell
cd dist\windows-x64
Get-Content SHA256SUMS.txt | ForEach-Object {
    $expected, $file = $_ -split '\s+', 2
    $actual = (Get-FileHash -Algorithm SHA256 $file).Hash.ToLowerInvariant()
    "{0}: {1}" -f $file, $(if ($actual -eq $expected) { 'OK' } else { "MISMATCH ($actual)" })
}
```

### Rebuild Natively on Windows 10/11
```powershell
# Requires Blood 0.0.20+, LLVM clang/lld-link, and Windows 10/11 SDK
.\windows\build-windows.ps1 -OutDir dist\windows-x64
# Optional Authenticode signing:
.\windows\build-windows.ps1 -OutDir dist\windows-x64 -SignThumbprint <CERT_SHA1>
```

### Run Side-by-Side Benchmark Harness vs `frame-rust.exe`
```powershell
.\windows\bench-windows.ps1 `
    -BloodDir dist\windows-x64 `
    -RustDir C:\path\to\frame-rust-v3.0.0-win64-portable `
    -FixtureDir bench\fixtures\data `
    -DurationSec 10 `
    -TargetFps 30,60 `
    -PresentMonExe C:\path\to\PresentMon.exe
```
Collects Cold Load (ms), Working Set p50/max (MB), Private Commit p50/max (MB), CPU ms/s, CLI throughput (`pkg-extract`, `scene-dump`), and optional PresentMon DX12 frame pacing (`p50`/`p95`/`p99` ms + GPU busy time) into `windows\bench-windows-results.json`.

### Reproducible Linux Cross-Build & Audit
```bash
./windows/cross-build.sh        # Rebuild all 3 Win64 PE32+ EXEs into dist/windows-x64/
python3 ./windows/audit-pe.py   # Re-run morluto/rea + PE32+ section/import/marker audit
```

### CI Automation
[`.github/workflows/windows.yml`](../.github/workflows/windows.yml) runs on `windows-latest`: installs LLVM + `anomalyco/blood` v0.0.20, generates fixtures, executes `blood check`, `blood lint`, `blood test --release`, invokes `windows/build-windows.ps1`, asserts zero hard `libmpv`/`WebView2Loader` imports via `llvm-objdump -p`, smoke-tests CLI/worker/UI binaries, and uploads `frame-blood-win64-portable.zip` + `SHA256SUMS.txt`.
