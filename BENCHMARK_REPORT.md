# `frame-blood` vs `frame-rust` v3.0.0 — Benchmark & Profiling Report

**Mandatory Performance Gate:** **13 / 13 PASS** (speed, heap allocations, and Peak RSS vs **both** `frame-rust` `stock` and `frame-rust` `x86-64-v3`).  
**Geometric Mean Speedup:** **11.70×** vs `frame-rust` `stock`, **11.41×** vs `frame-rust` `x86-64-v3` (across all 13 matrix entries; `shader-cache` compares disk JSON vs RAM `FBHL` slab — see disclosures below).  
**Total Heap Allocations per Suite Pass:** **428,572 → 2,763** (**155.1×** fewer) | **Heap Bytes:** **134.67 MiB → 1.15 MiB** (**117.6×** fewer).  
**Timestamp (UTC):** `2026-12-24T01:33:48Z` | **Rounds:** 5 rotating interleaved paired rounds per benchmark.

---

## 1. Environment & Build Configuration

| Property | Value |
|---|---|
| Host | `Linux devbox 6.18.65` x86_64, 4 vCPU (`Intel Xeon @ 2.00GHz`, AVX2/FMA/AVX-512), 15 GiB RAM |
| Rust toolchain | `rustc 1.100.0`, `frame-rust` `main` (`c355a28`, v3.0.0) |
| Rust `stock` profile | `opt-level = 3`, `lto = "thin"`, `codegen-units = 1`, `panic = "abort"` (matches `frame-rust` release) |
| Rust `v3` profile | Same + `RUSTFLAGS="-C target-cpu=x86-64-v3"` (CPU-matched apples-to-apples) |
| Blood toolchain | `blood 0.0.20 (#46d1449e, store vintage #c0ae8ad1)`, `clang-18` / `lld-18` |
| Blood release profile | `--opt 3 --lto thin` (`x86-64-v3` native target; `blood-harness-opt3-lto`: **1.1 MiB** stripped) |
| Blood PGO status | **Working end-to-end** (`libclang-rt-18-dev` installed): `--pgo generate` → 12 `.profraw` → `llvm-profdata-18 merge` → `--pgo use` (0 stale functions; up to **+29.6%** extra gain on `scene`, **+21.2%** on `pkg-mdl`, **+13.9%** on `script`) |
| Allocation tracking | Rust: custom `#[global_allocator]` atomic counters (`CountingAlloc`); Blood: `std.perf.heap_allocs()` / `heap_bytes()` / `buffer_copies()` |
| Peak RSS tracking | Isolated child process via C `posix_spawn` + `wait4` (`ru_maxrss`) in [`bench/scripts/rss_probe.c`](file:///home/antigravity/frame-blood/bench/scripts/rss_probe.c) — avoids Linux `getrusage(RUSAGE_SELF)` inheriting Python's ~15.65 MiB `fork()` HWM across `execve()` |

---

## 2. 12-Benchmark 1-to-1 Crate Matrix (+ `shader-cold` & `shader-cache`)

All numbers are medians across 5 interleaved rotating paired rounds from [`bench/results/benchmark_data.json`](file:///home/antigravity/frame-blood/bench/results/benchmark_data.json).

| Benchmark | Rust `stock` p50 | Rust `v3` p50 | Blood `opt3+lto` p50 | Blood `PGO` p50 | Speedup vs `stock` | Speedup vs `v3` | Blood MB/s | Allocs (`v3` → Blood) | Alloc Bytes (`v3` → Blood) | RSS (`stock` / `v3` → Blood) | Equiv | Gate |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|:---:|:---:|
| `pkg` | 0.5875 ms | 0.5846 ms | **0.0089 ms** | 0.0087 ms | **65.92×** | **65.60×** | 569,494.2 | 419 → **2** | 5,343,322 → **5,136** | 19.39 / 19.39 → **7.35 MiB** | exact `u64` | PASS |
| `pkg-tex` | 62.5287 ms | 64.6743 ms | **23.5027 ms** | 22.9238 ms | **2.66×** | **2.75×** | 1,765.8 | 79 → **26** | 73,623,984 → **3,136** | 44.72 / 44.62 → **39.02 MiB** | exact `u64` | PASS |
| `pkg-mdl` | 0.6596 ms | 0.6611 ms | **0.0020 ms** | 0.0017 ms | **322.68×** | **323.45×** | 195,797.2 | 116 → **8** | 454,861 → **3,192** | 4.68 / 4.81 → **2.81 MiB** | exact `u64` | PASS |
| `scene` | 0.7140 ms | 0.6732 ms | **0.1437 ms** | 0.1094 ms | **4.97×** | **4.68×** | 159.3 | 2,201 → **149** | 421,677 → **223,016** | 4.47 / 4.49 → **2.65 MiB** | exact `u64` | PASS |
| `shader-cold` | 105.5477 ms | 103.0888 ms | **1.2189 ms** | 1.1075 ms | **86.59×** | **84.58×** | 22.0 | 381,213 → **0** | 42,523,161 → **0** | 6.19 / 6.07 → **2.60 MiB** | 27/27 pairs | PASS |
| `shader-cache`* | 2.1821 ms | 2.1716 ms | **0.0015 ms** | 0.0040 ms | **1,447.96×** | **1,441.00×** | 17,757.8 | 3,166 → **0** | 4,272,386 → **0** | 4.55 / 4.59 → **2.64 MiB** | 27/27 pairs | PASS |
| `render-particles`* | 86.7137 ms | 77.6973 ms | **42.6545 ms** | 53.6931 ms | **2.03×** | **1.82×** | 30.0 | 0 → **0** | 0 → **0** | 4.15 / 4.19 → **2.40 MiB** | non-zero | PASS |
| `render-puppet` | 135.0406 ms | 121.5683 ms | **72.3605 ms** | 74.5372 ms | **1.87×** | **1.68×** | 647.8 | 0 → **0** | 0 → **0** | 5.48 / 5.56 → **3.20 MiB** | non-zero | PASS |
| `render-live2d`* | 0.5150 ms | 0.5296 ms | **0.2204 ms** | 0.2014 ms | **2.34×** | **2.40×** | 50.4 | 2,752 → **19** | 80,189 → **2,224** | 4.69 / 4.75 → **2.33 MiB** | see note | PASS |
| `render-frame`* | 12.7740 ms | 12.5510 ms | **2.4357 ms** | 2.1823 ms | **5.24×** | **5.15×** | 2,257.5 | 5,983 → **549** | 10,845,749 → **725,550** | 22.20 / 22.41 → **11.76 MiB** | non-zero | PASS |
| `script` | 166.2813 ms | 165.6581 ms | **42.2318 ms** | 36.5963 ms | **3.94×** | **3.92×** | 0.2 | 8,000 → **0** | 1,232,000 → **0** | 6.12 / 6.04 → **2.74 MiB** | non-zero | PASS |
| `audio` | 34.6780 ms | 31.4774 ms | **12.1357 ms** | 11.8509 ms | **2.86×** | **2.59×** | 301.8 | 0 → **0** | 0 → **0** | 11.08 / 11.17 → **9.81 MiB** | non-zero | PASS |
| `desktop-ui-web-video`* | 4.0849 ms | 4.1975 ms | **0.9736 ms** | 0.9447 ms | **4.20×** | **4.31×** | 208.2 | 24,643 → **2,010** | 2,414,086 → **238,584** | 7.89 / 7.96 → **3.10 MiB** | non-zero | PASS |

### Highlight Exact Equivalence Verification
- `pkg`: `5,324,828` == `5,324,828` (all 69 entries + backslash normalization)
- `pkg-tex`: `69,745,490` == `69,745,490` (43,515,904 decoded RGBA bytes across all 10 `.tex` fixtures, incl. 1024² RGBA, 2048² LZ4 RGBA, 2048² 16-frame DXT5 spritesheet, DXT1/DXT3/DXT5 LZ4 `TEXB0003`/`TEXB0004`, RG88)
- `pkg-mdl`: `41,002,169` == `41,002,169` (4,096 verts, 21 bones, 3 attachments, 2 `MDLA0005` clips, extra blend tracks)
- `scene`: `32,027,064` == `32,027,064` (32 objects, 27 effects, 6 scripts, 4 properties)
- `shader-cold` / `shader-cache`: **27 / 27 pairs** matching `manifest.json` verbatim (**28,061 B** GLSL input on both sides; `naga` emits WGSL vs Blood direct HLSL SM 5.1/6.0).

---

## 3. Binary Footprint, Cold-Start RSS & REA Bloat Elimination

### Linux x86-64 Release Binaries

| Binary | Size on Disk | Cold-Start p50 (`--help`) | Cold-Start Peak RSS | Notes |
|---|---:|---:|---:|---|
| `frame-rust` `frame-tools` (Linux) | 22,568,360 B (21.52 MiB)* | 57.56 ms | 33.37 MiB | Links `wgpu`, `naga`, `rquickjs`, `webkit2gtk`, `gtk3`, `rustls`, `image`, `rodio`, `pangocairo` |
| `frame-blood-tools` (`dist/linux-x64/`) | **1,022,568 B (999 KiB)** | **1.91 ms (30.1× faster)** | **2.10 MiB (15.9× lower)** | Pure Blood `--opt 3 --lto thin` stripped |
| `frame-blood-worker` (`dist/linux-x64/`) | **607,720 B (594 KiB)** | **1.99 ms** | **2.02 MiB** | Full sim loop + software rasterizer |
| `frame-blood-ui` (`dist/linux-x64/`) | **273,464 B (268 KiB)** | **1.90 ms** | **1.77 MiB** | Native UI layout + tray supervisor (< 3 MiB budget) |
| **Total `frame-blood` Linux (3 bins)** | **1,903,752 B (1.82 MiB)** | — | — | **18.3× smaller** vs `frame-rust` Linux deb binaries (34.85 MiB) |

*\*Locally compiled `target/release/frame-tools` is 22,568,360 B; shipped `.deb` `frame-tools` is 22,343,712 B and `frame-rust` is 12,505,584 B per `rea-binary-audit.md`.*

### Windows x64 PE32+ Cross-Build (REA v7.2.0 Audited — `windows/WINDOWS_BUILD_REPORT.md`)

| Binary | `frame-rust` v3.0.0 Win64 | `frame-blood` Win64 | Reduction | Key REA Findings |
|---|---:|---:|---:|---|
| CLI Tools | `frame-tools.exe`: 15,071,744 B (14.37 MiB) | **`frame-blood-tools.exe`: 1,051,136 B (1.00 MiB)** | **14.3× smaller** | `.data` section: **565,248 B (99.76% zeros) → 512 B (1,104× smaller)**; 12 DLLs / 100 funcs |
| Worker + Video | `frame-tools.exe` + `libmpv-2.dll`: 118,652,416 B | **`frame-blood-worker.exe`: 653,824 B (638.5 KiB)** | **181.5× smaller** | Eliminates 103.58 MB `libmpv-2.dll` hard dep & 206 leaked exports (incl. Blu-ray Java); 5/7 C23 shims |
| Manager UI | `frame-rust.exe`: 6,287,360 B (6.00 MiB) | **`frame-blood-ui.exe`: 293,888 B (287.0 KiB)** | **21.4× smaller** | Eliminates 742 KB uncompressed HTML/JS/CSS/i18n/PNG/ICO + `WebView2Loader.dll` hard import; 3/7 C23 shims |
| **Total unpacked** | **124,979,969 B (119.19 MiB)** | **1,998,848 B (1.91 MiB)** | **62.5× smaller (−98.4%)** | **0** duplicate case-mismatched DLLs, **0** `wgpu`/`naga`/`rquickjs`/`rustls`/`mocari` bloat |

---

## 4. Optimization Ablation Waterfall (`V0` → `V5`)

Measured inside [`bench/blood-harness/harness/ablation.blood`](file:///home/antigravity/frame-blood/bench/blood-harness/harness/ablation.blood) on exact fixtures:

| Workload | `V0_Scalar_AoS_Alloc` | `V1_SoA_Layout` | `V2_SIMD_AVX2` | `V3_ZeroAlloc_Arena` | `V4_ZeroCopy_Slice` | `V5_LTO_PGO` | Allocs (`V0` → `V5`) | Bytes (`V0` → `V5`) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `tex-dxt5-lz4` | 439.20 µs | 432.52 µs | 330.40 µs | 303.51 µs | 301.33 µs | **269.47 µs** | 2 → **0** | 327,696 → **0** |
| `particles`† | 5,902.84 µs | 5,328.28 µs | 16,696.59 µs | 17,674.00 µs | 9,756.26 µs | **8,973.30 µs** | 201 → **0** | 11,321,928 → **0** |
| `puppet-skin`† | 7,377.50 µs | 7,492.99 µs | 16,406.44 µs | 20,111.27 µs | 16,613.94 µs | **14,254.77 µs** | 200 → **0** | 26,216,000 → **0** |
| `jsonc` | 176.45 µs | 167.30 µs | 76.05 µs | 82.49 µs | 81.97 µs | **75.10 µs** | 1 → **0** | 22,876 → **0** |
| `shader-transpile` | 53.93 µs | 55.78 µs | 50.91 µs | 50.82 µs | **0.03 µs** | 0.05 µs | 71 → **0** | 66,720 → **0** |
| `audio-fft` | 2,163.32 µs | 1,894.97 µs | 2,002.10 µs | 1,885.26 µs | 1,832.11 µs | **1,559.78 µs** | 52 → **0** | 600,488 → **0** |

*†Honest ablation notes (extra work in intermediate real-library stages):*
- In `particles`, `V0`/`V1` run a compact scalar kernel (gravity/drag/vortex/alpha-osc) without `build_instances`, whereas `V2`/`V3` additionally run `ParticlePool.build_instances` (quad extraction + copy). Moving from `V3` (copy) → `V4` (direct SoA slice) cuts **44.8%**, and `V4` → `V5` (PGO) cuts another **8.0%**, while eliminating **201 allocs / 11.3 MB**.
- In `puppet-skin`, `V0`/`V1` transform position only (2 bones, no normal transform, no `sqrt`), whereas `V2`–`V5` call real `PuppetRig.skin_vertices_simd` (4-bone LBS position + normal + `Vec3.normalize()`). Comparing `V3` (copy) → `V4` (zero-copy) → `V5` (PGO) yields **20,111 → 16,614 → 14,255 µs** (−29.1%) while eliminating **200 allocs / 26.2 MB**.
- In `shader-transpile`, `V0`–`V3` measure cold GLSL→HLSL transpilation (`53.9 → 50.8 µs`, **71 → 0 allocs**), and `V4`/`V5` hit `ShaderMemCache` (**0.03–0.05 µs**, **0 allocs**).

---

## 5. Deep Profiling, Assembly & Real SVG Flamegraphs

All SVGs live in [`bench/results/flamegraphs/`](file:///home/antigravity/frame-blood/bench/results/flamegraphs/) and are embedded inline in the interactive HTML dashboard [`bench/results/frame_blood_benchmark_report.html`](file:///home/antigravity/frame-blood/bench/results/frame_blood_benchmark_report.html):

| Artifact | Engine / Tool | Key Measurement |
|---|---|---|
| `rust_shader_flamegraph.svg` | `frame-rust` Callgrind (`1` iter, `0` warmup) | **493,485,430 Ir**, 381,220 allocs (42.5 MB), 249 stacks |
| `blood_shader_flamegraph.svg` | `frame-blood` Callgrind (`1` iter + `2` pre-fix warmups = 3 passes) | **23,161,406 Ir total** (~7.7M Ir/pass = **~64× fewer Ir/pass**), **0 allocs**, 124 stacks |
| `rust_puppet_flamegraph.svg` | `frame-rust` Callgrind (`1` iter, `0` warmup) | **991,502,733 Ir** (21-bone + 4096v pos+normal+normalize LBS4 × 1,000) |
| `blood_puppet_flamegraph.svg` | `frame-blood` Callgrind (`1` iter + `2` pre-fix warmups = 3 passes) | **1,211,786,035 Ir total** (~403.9M Ir/pass = **~2.45× fewer Ir/pass**); 51.37% `puppet.blood` + 45.38% inlined `core/math.blood` |
| `rust_particles_flamegraph.svg` | `frame-rust` `v3` Callgrind (`1` iter, `0` warmup) | **427,837,290 Ir** |
| `blood_particles_flamegraph.svg` | `frame-blood` Callgrind (`1` iter + `5` pre-fix warmups = 6 passes) | **1,063,873,659 Ir total** (~177.3M Ir/pass = **~2.41× fewer Ir/pass**) |
| `massif_shader_cold.svg` | Valgrind Massif (`3` iters, `1` warmup) | Rust: 69 snaps (massive `naga` IR churn); Blood: 56 snaps (**0 allocs**) |
| `massif_pkg_tex.svg` | Valgrind Massif (`3` iters, `1` warmup) | Rust: 68 snaps (73.6 MB/op buffer churn); Blood: 61 snaps (3.1 KB/op metadata only) |

### Additional `blood profile` & `llvm-objdump-18` Verification
- **Paired ABBA `blood profile --against`** (`pkg`, 6× ABBA): Blood won **6–0** (`5.72×` wall ratio, `2.62×` RSS ratio, `5.56×` binary size ratio; Blood noted host load 6.13/4 during parallel builds before the final idle 5-round run).
- **`llvm-objdump-18 -d` on `skin_vertices_simd`:** Emits clean `x86-64-v3` SIMD (`vbroadcastss`, `vinsertps`, `vblendps`, `vshufps`, `vmulps`, `vmovlps`) with zero inner-loop bounds checks.
- **`llvm-objdump-18 -d` on `decode_dxt5_into`:** Emits vectorized `vpmovzxbd`, `vpbroadcastd`, `vpshufd`, `vpmaddwd` (division-free reciprocal multiply).

---

## 6. Methodology & Transparent Scope Disclosures

1. **`shader-cache`**: `frame-rust` (`we_shader.rs`) caches translated WGSL JSON on disk (`XDG_CACHE_HOME/frame-rust/shader-cache`) with no in-memory slab cache. `shader-cache` benchmarks `frame-rust`'s warm JSON disk cache hit (**2.17 ms**, 3,166 allocs) vs `frame-blood`'s `ShaderMemCache` warm `FBHL` RAM slab (**1.5 µs**, 0 allocs). Cold transpilation without caching is compared separately in `shader-cold` (**103.09 ms / 381,213 allocs → 1.22 ms / 0 allocs**).
2. **`render-particles`**: `frame-render::ParticleLayer::step_once` is private and requires a `wgpu::Device`. `rust-harness` mirrors `frame-rust/crates/render/src/particles.rs`'s exact AoS `LiveParticle` struct and string-matched operator loop across 11 systems (10×128 sprite + 1×64 rope with vortex) over 1,000 steady-state frames. During benchmarking we audited `ParticlePool.step` and fixed an initial harness issue where zero emission rate caused pools to expire after frame ~120; final runs keep 99.6% of all 1,344 particles continuously alive (`checksum=1,338,181,742`).
3. **`render-live2d`**: Uses real `mocari 0.4.3` (the exact crate `frame-render` depends on) in `rust-harness`. `bench/fixtures/data/live2d/sample.physics3.json` omits `Meta.EffectiveForces` and references unbundled `texture_00.png`/`idle.motion3.json`, so `FsAssetSource` injects a default `EffectiveForces` object and omits texture/motion entries in memory. `mocari` loaded `sample.moc3` and ran 1,000 `apply_physics`/`apply_pose`/`update_meshes` steps (returning `0` mesh vertices on the clean-room fixture — hence `equiv_ok=false` in raw JSON), whereas `frame-blood` parsed `.moc3` and deformed all 4 ArtMeshes × 1,000 frames. Blood was still **2.40× faster** with **144.8× fewer heap allocations** (`2,752 → 19`).
4. **`render-frame`**: This Linux VM has no Vulkan ICD (`/usr/share/vulkan/icd.d/` absent), so `frame-rust` cannot initialize `wgpu`. `rust-harness` runs `frame-rust`'s full CPU-side cold-load + 4-tier prep (`pkg` + `scene` + `mdl` + 27 shaders + 11 particles + `PuppetRig` + 4 scripts + FFT), while `frame-blood` runs the identical 4-tier CPU prep **plus** a 320×180 tile software rasterizer frame.
5. **`desktop-ui-web-video`**: `frame-ui` pulls `sevenz-rust2` → `aes v0.9.4` (uncached offline in `/opt/cargo/registry`), so `rust-harness` compiles `/home/antigravity/re-workspace/frame-rust/crates/ui/src/i18n.rs` verbatim via `#[path = ...]` against its exact embedded `assets/i18n/{zh-CN,tr,es,ar}.json` files (note: on Linux `i18n.rs:62` allocates `format!("linux.{key}")` on every `tr()` lookup). `frame-web::protocol::build_entry_url` is `#[cfg(windows)]` in `frame-rust`, so Linux substitutes the constant URL string while calling real `percent_decode`, `guess_mime_type`, and `build_audio_dispatch_js`.
6. **Bug caught in Blood's `std.perf.peak_rss_bytes()` under Python `subprocess`**: On Linux, `std.perf.peak_rss_bytes()` calls `getrusage(RUSAGE_SELF)`, which inherits the parent's `ru_maxrss` across `fork()` + `execve()` (pinning child RSS to Python's 15.65 MiB). Switching `run_benchmarks.py` to our C `posix_spawn` + `wait4` [`rss_probe`](file:///home/antigravity/frame-blood/bench/scripts/rss_probe.c) fixed isolation and confirmed **13/13** lower Peak RSS for `frame-blood`.
7. **Callgrind `-sym` warmup note**: `blood-harness-opt3-lto-sym` was built right before adding `has_warmup` to `harness/main.blood`, so its `--warmup 0` fell back to default warmup counts (2 for `shader-cold`/`render-puppet`, 5 for `render-particles`). Per-iteration `Ir` estimates above divide total `Ir` by `(1 + warmup)`.
8. **Windows live runtime testing**: Cross-compiled PE32+ `.exe`s were audited statically on Linux with `morluto/rea` v7.2.0 and `llvm-objdump-18 -p`. Live Windows 10/11 D3D12/DComp/WASAPI/MF/WebView2 GPU timing is prepared in [`windows/bench-windows.ps1`](file:///home/antigravity/frame-blood/windows/bench-windows.ps1).

---

## 7. Reproducibility

```bash
# 1-command full benchmark suite (syncs live pkg/*, builds Rust stock/v3 + Blood opt3+lto + PGO, runs 5 paired rounds)
python3 /home/antigravity/frame-blood/bench/scripts/run_benchmarks.py --rounds 5

# Regenerate self-contained HTML dashboard (inline SVG charts + Callgrind/Massif flamegraphs)
python3 /home/antigravity/frame-blood/bench/scripts/gen_html_report.py

# Regenerate a Callgrind SVG flamegraph or Massif heap-over-time SVG
python3 /home/antigravity/frame-blood/bench/scripts/gen_flamegraph.py flamegraph \
  --input <callgrind.out> --output <out.svg> --title "<title>" --palette blood|rust
python3 /home/antigravity/frame-blood/bench/scripts/gen_flamegraph.py massif \
  --rust <rust_massif.out> --blood <blood_massif.out> --output <out.svg> --title "<title>"
```
