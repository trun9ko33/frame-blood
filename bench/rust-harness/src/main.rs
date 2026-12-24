use std::alloc::{GlobalAlloc, Layout, System};
use std::collections::BTreeMap;
use std::fs;
use std::hint::black_box;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Instant;

use frame_audio::SpectrumAnalyzer;
use frame_desktop_host::monitor::{MonitorInfo, MonitorTopologyDiff, PixelRect};
use frame_desktop_host::pause::{
    AppPauseRule, AppRuleBehavior, FullscreenPauseScope, PausePolicy, PauseSignals,
    evaluate_pause_states,
};
use frame_pkg::{MdlFile, PkgArchive, TexFile};
use frame_render::puppet::PuppetRig;
use frame_render::translate_we_shader_pair;
use frame_scene::{SceneDocument, WallpaperProject, jsonc::sanitize_jsonc};
use frame_script::{ScriptLayerInfo, ScriptValue, SceneScriptEngine};
pub mod protocol {
    pub const ZH_CN_JSON: &str =
        include_str!("/home/antigravity/re-workspace/frame-rust/crates/ui/assets/i18n/zh-CN.json");
    pub const TR_JSON: &str =
        include_str!("/home/antigravity/re-workspace/frame-rust/crates/ui/assets/i18n/tr.json");
    pub const ES_JSON: &str =
        include_str!("/home/antigravity/re-workspace/frame-rust/crates/ui/assets/i18n/es.json");
    pub const AR_JSON: &str =
        include_str!("/home/antigravity/re-workspace/frame-rust/crates/ui/assets/i18n/ar.json");
}
#[path = "/home/antigravity/re-workspace/frame-rust/crates/ui/src/i18n.rs"]
mod ui_i18n;
use ui_i18n::tr as ui_tr;
use frame_video::scaling::VideoScaleMode;
use frame_web::protocol::{guess_mime_type, percent_decode};
use frame_web::shim::build_audio_dispatch_js;
use mocari::assets::{AssetSource, load_model_runtime_from_source};
use serde::Deserialize;
use serde_json::Value;

// --- Exact global allocator tracking ---
struct CountingAlloc;

static ALLOC_COUNT: AtomicU64 = AtomicU64::new(0);
static ALLOC_BYTES: AtomicU64 = AtomicU64::new(0);
static DEALLOC_COUNT: AtomicU64 = AtomicU64::new(0);
static LIVE_BYTES: AtomicU64 = AtomicU64::new(0);
static PEAK_BYTES: AtomicU64 = AtomicU64::new(0);

#[global_allocator]
static GLOBAL: CountingAlloc = CountingAlloc;

unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let ptr = unsafe { System.alloc(layout) };
        if !ptr.is_null() {
            let sz = layout.size() as u64;
            ALLOC_COUNT.fetch_add(1, Ordering::Relaxed);
            ALLOC_BYTES.fetch_add(sz, Ordering::Relaxed);
            let live = LIVE_BYTES.fetch_add(sz, Ordering::Relaxed) + sz;
            let mut peak = PEAK_BYTES.load(Ordering::Relaxed);
            while live > peak {
                match PEAK_BYTES.compare_exchange_weak(
                    peak,
                    live,
                    Ordering::Relaxed,
                    Ordering::Relaxed,
                ) {
                    Ok(_) => break,
                    Err(cur) => peak = cur,
                }
            }
        }
        ptr
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        DEALLOC_COUNT.fetch_add(1, Ordering::Relaxed);
        LIVE_BYTES.fetch_sub(layout.size() as u64, Ordering::Relaxed);
        unsafe { System.dealloc(ptr, layout) }
    }

    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        let new_ptr = unsafe { System.realloc(ptr, layout, new_size) };
        if !new_ptr.is_null() {
            ALLOC_COUNT.fetch_add(1, Ordering::Relaxed);
            let old = layout.size() as u64;
            let new = new_size as u64;
            if new >= old {
                let delta = new - old;
                ALLOC_BYTES.fetch_add(new, Ordering::Relaxed);
                let live = LIVE_BYTES.fetch_add(delta, Ordering::Relaxed) + delta;
                let mut peak = PEAK_BYTES.load(Ordering::Relaxed);
                while live > peak {
                    match PEAK_BYTES.compare_exchange_weak(
                        peak,
                        live,
                        Ordering::Relaxed,
                        Ordering::Relaxed,
                    ) {
                        Ok(_) => break,
                        Err(cur) => peak = cur,
                    }
                }
            } else {
                ALLOC_BYTES.fetch_add(new, Ordering::Relaxed);
                LIVE_BYTES.fetch_sub(old - new, Ordering::Relaxed);
            }
        }
        new_ptr
    }
}

#[derive(Clone, Copy)]
struct AllocSnap {
    count: u64,
    bytes: u64,
}

fn alloc_snap() -> AllocSnap {
    AllocSnap {
        count: ALLOC_COUNT.load(Ordering::Relaxed),
        bytes: ALLOC_BYTES.load(Ordering::Relaxed),
    }
}

fn peak_rss_bytes() -> u64 {
    if let Ok(status) = fs::read_to_string("/proc/self/status") {
        for line in status.lines() {
            if let Some(rest) = line.strip_prefix("VmHWM:") {
                let kb: u64 = rest
                    .split_whitespace()
                    .next()
                    .and_then(|s| s.parse().ok())
                    .unwrap_or(0);
                return kb * 1024;
            }
        }
    }
    0
}

fn percentile_sorted(vals: &[u64], pct: f64) -> u64 {
    if vals.is_empty() {
        return 0;
    }
    let idx = ((vals.len() - 1) as f64 * pct).round() as usize;
    vals[idx.min(vals.len() - 1)]
}

#[derive(Clone)]
struct BenchResult {
    name: String,
    iters: u64,
    warmup: u64,
    bytes_per_op: u64,
    p50_ns: u64,
    p95_ns: u64,
    p99_ns: u64,
    min_ns: u64,
    max_ns: u64,
    total_ns: u64,
    allocs_per_op: f64,
    alloc_bytes_per_op: f64,
    total_allocs: u64,
    total_alloc_bytes: u64,
    peak_rss_bytes: u64,
    checksum: u64,
    note: String,
}

impl BenchResult {
    fn to_json(&self) -> String {
        let mb_s = if self.bytes_per_op > 0 && self.p50_ns > 0 {
            (self.bytes_per_op as f64 / (1024.0 * 1024.0)) / (self.p50_ns as f64 * 1e-9)
        } else {
            0.0
        };
        let esc_note = self.note.replace('\\', "\\\\").replace('"', "\\\"");
        format!(
            "{{\"bench\":\"{}\",\"iters\":{},\"warmup\":{},\"bytes_per_op\":{},\"p50_ns\":{},\"p95_ns\":{},\"p99_ns\":{},\"min_ns\":{},\"max_ns\":{},\"total_ns\":{},\"mb_per_s\":{:.3},\"allocs_per_op\":{:.3},\"alloc_bytes_per_op\":{:.1},\"total_allocs\":{},\"total_alloc_bytes\":{},\"peak_rss_bytes\":{},\"checksum\":{},\"note\":\"{}\"}}",
            self.name,
            self.iters,
            self.warmup,
            self.bytes_per_op,
            self.p50_ns,
            self.p95_ns,
            self.p99_ns,
            self.min_ns,
            self.max_ns,
            self.total_ns,
            mb_s,
            self.allocs_per_op,
            self.alloc_bytes_per_op,
            self.total_allocs,
            self.total_alloc_bytes,
            self.peak_rss_bytes,
            self.checksum,
            esc_note
        )
    }
}

fn run_bench<F>(
    name: &str,
    iters: u64,
    warmup: u64,
    bytes_per_op: u64,
    note: &str,
    mut f: F,
) -> BenchResult
where
    F: FnMut(u64) -> u64,
{
    let mut last_ck = 0u64;
    for w in 0..warmup {
        last_ck = black_box(f(w));
    }
    let mut samples = Vec::with_capacity(iters as usize);
    let a0 = alloc_snap();
    let t_all0 = Instant::now();
    for i in 0..iters {
        let t0 = Instant::now();
        let ck = black_box(f(i));
        let dt = t0.elapsed().as_nanos() as u64;
        samples.push(dt);
        last_ck = ck;
    }
    let total_ns = t_all0.elapsed().as_nanos() as u64;
    let a1 = alloc_snap();
    samples.sort_unstable();
    let total_allocs = a1.count.saturating_sub(a0.count);
    let total_alloc_bytes = a1.bytes.saturating_sub(a0.bytes);
    BenchResult {
        name: name.to_string(),
        iters,
        warmup,
        bytes_per_op,
        p50_ns: percentile_sorted(&samples, 0.50),
        p95_ns: percentile_sorted(&samples, 0.95),
        p99_ns: percentile_sorted(&samples, 0.99),
        min_ns: *samples.first().unwrap_or(&0),
        max_ns: *samples.last().unwrap_or(&0),
        total_ns,
        allocs_per_op: total_allocs as f64 / iters.max(1) as f64,
        alloc_bytes_per_op: total_alloc_bytes as f64 / iters.max(1) as f64,
        total_allocs,
        total_alloc_bytes,
        peak_rss_bytes: peak_rss_bytes(),
        checksum: last_ck,
        note: note.to_string(),
    }
}

#[inline]
fn fnv1a_bytes(bytes: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &b in bytes {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    h
}

// --- 1. pkg ---
fn bench_pkg(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let raw = fs::read(fx.join("sample.pkg")).expect("read sample.pkg");
    let raw_len = raw.len() as u64;
    // Pre-collect normalized lookup keys for all entries (matching Blood harness).
    let init = PkgArchive::from_bytes(raw.clone()).expect("parse sample.pkg");
    let paths: Vec<String> = init
        .entries()
        .iter()
        .map(|e| frame_pkg::normalize_virtual_path(&e.normalized_path))
        .collect();
    run_bench(
        "pkg",
        iters,
        warmup,
        raw_len,
        "frame_pkg::PkgArchive::from_bytes + 69-entry lookup/sum",
        |_| {
            let pkg = PkgArchive::from_bytes(raw.clone()).expect("pkg parse");
            let mut sum = 0u64;
            for p in &paths {
                if let Some(bytes) = pkg.get_bytes(p) {
                    sum = sum.wrapping_add(bytes.len() as u64);
                    if !bytes.is_empty() {
                        sum = sum.wrapping_add(bytes[0] as u64);
                        sum = sum.wrapping_add(bytes[bytes.len() - 1] as u64);
                    }
                }
            }
            sum
        },
    )
}

// --- 2. pkg-tex ---
const TEX_FILES: &[&str] = &[
    "dxt1_256.tex",
    "dxt3_256.tex",
    "dxt5_lz4_texb3_256.tex",
    "dxt5_lz4_texb4_256.tex",
    "rg88_256.tex",
    "rgba8888_256.tex",
    "rgba8888_1024.tex",
    "rgba8888_lz4_2048.tex",
    "spritesheet_16f_1024.tex",
    "spritesheet_16f_2048.tex",
];

fn bench_pkg_tex(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let tex_dir = fx.join("tex");
    let blobs: Vec<Vec<u8>> = TEX_FILES
        .iter()
        .map(|n| fs::read(tex_dir.join(n)).expect("read tex"))
        .collect();
    let mut out_bytes = 0u64;
    for b in &blobs {
        let tf = TexFile::from_bytes(b).expect("tex parse");
        let dec = tf.decode_image_to_rgba(0).expect("tex decode");
        out_bytes += dec.pixels.len() as u64;
    }
    run_bench(
        "pkg-tex",
        iters,
        warmup,
        out_bytes,
        "frame_pkg::TexFile::from_bytes + decode_image_to_rgba(0) across 10 .tex fixtures",
        |_| {
            let mut sum = 0u64;
            for b in &blobs {
                let tf = TexFile::from_bytes(b).expect("tex");
                let dec = tf.decode_image_to_rgba(0).expect("dec");
                let len = dec.pixels.len();
                sum = sum.wrapping_add(len as u64);
                let mut i = 0usize;
                while i < len {
                    sum = sum.wrapping_add(dec.pixels[i] as u64);
                    i += 257;
                }
            }
            sum
        },
    )
}

// --- 3. pkg-mdl ---
fn bench_pkg_mdl(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let raw = fs::read(fx.join("sample.mdl")).expect("read sample.mdl");
    run_bench(
        "pkg-mdl",
        iters,
        warmup,
        raw.len() as u64,
        "frame_pkg::MdlFile::from_bytes (21 bones, 4096v, 2 submeshes, 3 att, 2 MDLA0005 clips)",
        |_| {
            let mdl = MdlFile::from_bytes(&raw).expect("mdl");
            let vcnt = mdl
                .submeshes
                .iter()
                .map(|s| s.vertices.len() as u64)
                .sum::<u64>();
            let bcnt = mdl.skeleton.as_ref().map_or(0, |s| s.bones.len() as u64);
            let acnt = mdl.animations.len() as u64;
            let kcnt = mdl
                .animations
                .iter()
                .map(|a| a.extra_tracks.len() as u64 + a.bone_tracks.len() as u64)
                .sum::<u64>();
            let att = mdl.attachments.len() as u64;
            vcnt * 10000 + bcnt * 100 + acnt * 10 + att + kcnt
        },
    )
}

// --- 4. scene ---
fn bench_scene(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let s_raw = fs::read_to_string(fx.join("scene/scene.json")).expect("read scene.json");
    let p_raw = fs::read_to_string(fx.join("scene/project.json")).expect("read project.json");
    let total_bytes = (s_raw.len() + p_raw.len()) as u64;
    run_bench(
        "scene",
        iters,
        warmup,
        total_bytes,
        "frame_scene::sanitize_jsonc + SceneDocument::parse_str + WallpaperProject::parse_str",
        |_| {
            let s_clean = sanitize_jsonc(&s_raw);
            let p_clean = sanitize_jsonc(&p_raw);
            let doc = SceneDocument::parse_str(&s_clean).expect("scene parse");
            let proj = WallpaperProject::parse_str(&p_clean).expect("proj parse");
            let objs = doc.objects.len() as u64;
            let fx_cnt: u64 = doc.objects.iter().map(|o| o.effects.len() as u64).sum();
            let scr_cnt: u64 = doc
                .objects
                .iter()
                .map(|o| o.script_binding_count() as u64)
                .sum();
            let props = proj.general.properties.len() as u64;
            objs * 1_000_000 + fx_cnt * 1_000 + scr_cnt * 10 + props
        },
    )
}

// --- 5. shader (cold & disk cache hit) ---
#[derive(Deserialize)]
struct ShaderManifest {
    shaders: Vec<ShaderManifestEntry>,
}

#[derive(Deserialize)]
struct ShaderManifestEntry {
    name: String,
    vert: String,
    frag: String,
    #[allow(dead_code)]
    combos: Vec<String>,
}

fn load_shader_fixtures(fx: &Path) -> (Vec<(String, String, String)>, BTreeMap<String, String>) {
    let dir = fx.join("shaders");
    let m_raw = fs::read_to_string(dir.join("manifest.json")).expect("manifest.json");
    let m: ShaderManifest = serde_json::from_str(&m_raw).expect("parse manifest");
    let mut pairs = Vec::with_capacity(m.shaders.len());
    for e in m.shaders {
        let v = fs::read_to_string(dir.join(&e.vert)).expect("read vert");
        let f = fs::read_to_string(dir.join(&e.frag)).expect("read frag");
        pairs.push((e.name, v, f));
    }
    let mut headers = BTreeMap::new();
    for h in ["lighting.h", "blending.h"] {
        let hp = dir.join("common").join(h);
        if let Ok(txt) = fs::read_to_string(&hp) {
            headers.insert(format!("common/{h}"), txt.clone());
            headers.insert(h.to_string(), txt);
        }
    }
    (pairs, headers)
}

fn bench_shader(fx: &Path, iters: u64, warmup: u64, cold: bool) -> BenchResult {
    let (pairs, headers) = load_shader_fixtures(fx);
    let total_bytes: u64 = pairs
        .iter()
        .map(|(_, v, f)| (v.len() + f.len()) as u64)
        .sum();
    let combos: BTreeMap<String, i64> = BTreeMap::new();
    let name = if cold { "shader-cold" } else { "shader-cache" };
    let note = if cold {
        "frame_render::translate_we_shader_pair (naga GLSL->WGSL, cache disabled)"
    } else {
        "frame_render::translate_we_shader_pair (naga disk shader-cache hit)"
    };
    if !cold {
        // Warm cache once before measuring.
        for (sn, v, f) in &pairs {
            let _ = translate_we_shader_pair(v, f, &combos, |inc| {
                let norm = inc.replace('\\', "/");
                headers.get(&norm).or_else(|| headers.get(inc)).cloned()
            })
            .unwrap_or_else(|e| panic!("shader warm failed for {sn}: {e:?}"));
        }
    }
    run_bench(name, iters, warmup, total_bytes, note, |_| {
        let mut wgsl_bytes = 0u64;
        let mut ok = 0u64;
        for (sn, v, f) in &pairs {
            match translate_we_shader_pair(v, f, &combos, |inc| {
                let norm = inc.replace('\\', "/");
                headers.get(&norm).or_else(|| headers.get(inc)).cloned()
            }) {
                Ok((vs, fs)) => {
                    wgsl_bytes += (vs.wgsl.len() + fs.wgsl.len()) as u64;
                    ok += 1;
                }
                Err(e) => panic!("shader translate failed for {sn}: {e:?}"),
            }
        }
        ok * 1_000_000 + wgsl_bytes
    })
}

// --- 6. render-particles ---
// Mirrors frame-rust/crates/render/src/particles.rs exact AoS LiveParticle layout and operator loop
// (ParticleLayer::step_once is private and requires a wgpu::Device, disclosed in BENCHMARK_REPORT.md).
#[derive(Clone)]
struct AoSParticle {
    pos: [f32; 3],
    vel: [f32; 3],
    rot_z: f32,
    ang_vel_z: f32,
    base_size: f32,
    size: f32,
    base_alpha: f32,
    alpha: f32,
    base_color: [f32; 3],
    color: [f32; 3],
    age: f32,
    lifetime: f32,
    seed: f32,
    #[allow(dead_code)]
    frame_seed: usize,
}

struct AoSParticleSystem {
    particles: Vec<AoSParticle>,
    operators: Vec<&'static str>,
    is_rope: bool,
}

fn build_11_particle_systems() -> Vec<AoSParticleSystem> {
    let counts: [usize; 11] = [128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 64];
    let mut systems = Vec::with_capacity(11);
    for (si, &cnt) in counts.iter().enumerate() {
        let mut particles = Vec::with_capacity(cnt);
        let mut s: u64 = 0x9e3779b97f4a7c15u64.wrapping_add((si as u64 + 1) * 1337);
        let mut next_f = || -> f32 {
            s = s.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
            ((s >> 40) as f32) / 16777216.0
        };
        for i in 0..cnt {
            let fx = next_f();
            let fy = next_f();
            particles.push(AoSParticle {
                pos: [(fx - 0.5) * 800.0, (fy - 0.5) * 500.0, 0.0],
                vel: [(next_f() - 0.5) * 40.0, (next_f() - 0.5) * 40.0, 0.0],
                rot_z: next_f() * std::f32::consts::TAU,
                ang_vel_z: (next_f() - 0.5) * 1.2,
                base_size: 8.0 + next_f() * 24.0,
                size: 16.0,
                base_alpha: 0.6 + next_f() * 0.4,
                alpha: 0.8,
                base_color: [0.6 + next_f() * 0.4, 0.5 + next_f() * 0.5, 0.7 + next_f() * 0.3],
                color: [1.0, 1.0, 1.0],
                age: next_f() * 4.0,
                lifetime: 4.0 + next_f() * 2.0,
                seed: (i as f32 + 1.0) * 0.1732,
                frame_seed: i,
            });
        }
        let is_rope = si == 10;
        let ops = if is_rope {
            vec!["movement", "alphafade", "sizechange", "oscillatealpha"]
        } else {
            vec![
                "movement",
                "angularmovement",
                "alphafade",
                "sizechange",
                "colorchange",
                "oscillatealpha",
                "vortex",
            ]
        };
        systems.push(AoSParticleSystem {
            particles,
            operators: ops,
            is_rope,
        });
    }
    systems
}

fn step_aos_systems(systems: &mut [AoSParticleSystem], dt: f32) -> f32 {
    let mut energy = 0.0f32;
    let tau = std::f32::consts::TAU;
    for sys in systems.iter_mut() {
        for p in &mut sys.particles {
            p.age += dt;
            if p.age >= p.lifetime {
                p.age -= p.lifetime;
            }
            let u = (p.age / p.lifetime.max(1e-4)).clamp(0.0, 1.0);
            p.alpha = p.base_alpha;
            p.size = p.base_size;
            p.color = p.base_color;
            for &op in &sys.operators {
                match op {
                    "movement" => {
                        let damp = (1.0 - 0.15 * dt).clamp(0.0, 1.0);
                        p.vel[0] = (p.vel[0] + 0.0 * dt) * damp;
                        p.vel[1] = (p.vel[1] - 18.0 * dt) * damp;
                        p.vel[2] = (p.vel[2] + 0.0 * dt) * damp;
                        p.pos[0] += p.vel[0] * dt;
                        p.pos[1] += p.vel[1] * dt;
                        p.pos[2] += p.vel[2] * dt;
                    }
                    "angularmovement" => {
                        let damp = (1.0 - 0.05 * dt).clamp(0.0, 1.0);
                        p.ang_vel_z = (p.ang_vel_z + 0.2 * dt) * damp;
                        p.rot_z += p.ang_vel_z * dt;
                    }
                    "alphafade" => {
                        let mut mult = 1.0f32;
                        if u < 0.2 {
                            mult *= (u / 0.2).clamp(0.0, 1.0);
                        }
                        if u > 0.8 {
                            mult *= ((1.0 - u) / 0.2).clamp(0.0, 1.0);
                        }
                        p.alpha *= mult;
                    }
                    "sizechange" => {
                        p.size *= 0.8 + (1.4 - 0.8) * u;
                    }
                    "colorchange" => {
                        p.color[0] = p.base_color[0] + (0.2 - p.base_color[0]) * u;
                        p.color[1] = p.base_color[1] + (0.6 - p.base_color[1]) * u;
                        p.color[2] = p.base_color[2] + (1.0 - p.base_color[2]) * u;
                    }
                    "oscillatealpha" => {
                        let freq = 1.0 + 2.0 * (p.seed * 7.13).fract();
                        let wave = 0.5 + 0.5 * (p.age * freq + p.seed * tau).sin();
                        p.alpha *= 0.5 + 0.5 * wave;
                    }
                    "vortex" => {
                        let dx = p.pos[0];
                        let dy = p.pos[1];
                        let r2 = dx * dx + dy * dy + 100.0;
                        let inv_r = 1.0 / r2.sqrt();
                        let strength = 240.0 * inv_r * dt;
                        p.vel[0] += -dy * inv_r * strength;
                        p.vel[1] += dx * inv_r * strength;
                    }
                    _ => {}
                }
            }
            if sys.is_rope {
                energy += p.pos[0] * 0.001 + p.alpha;
            }
            energy += p.alpha * p.size * 0.01;
        }
    }
    energy
}

fn bench_particles(iters: u64, warmup: u64) -> BenchResult {
    let frames = 1000usize;
    let total_particles = 10 * 128 + 64;
    let mut systems = build_11_particle_systems();
    run_bench(
        "render-particles",
        iters,
        warmup,
        (total_particles * frames) as u64,
        "Mirror of frame_render::particles AoS LiveParticle + string-op loop (11 systems x steady-state 1000 frames; ParticleLayer::step_once private behind wgpu::Device)",
        |_| {
            let mut acc = 0.0f64;
            for _ in 0..frames {
                acc += step_aos_systems(&mut systems, 1.0 / 60.0) as f64;
            }
            acc.abs().to_bits()
        },
    )
}

// --- 7. render-puppet ---
fn bench_puppet(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let raw = fs::read(fx.join("sample.mdl")).expect("read sample.mdl");
    let mdl = MdlFile::from_bytes(&raw).expect("parse mdl");
    let anim_layers_json = vec![
        serde_json::json!({"animation": mdl.animations.first().map(|a| a.id).unwrap_or(0), "blend": 1.0, "rate": 1.0, "visible": true, "name": "idle"}),
        serde_json::json!({"animation": mdl.animations.get(1).map(|a| a.id).unwrap_or(1), "blend": 0.65, "rate": 1.0, "visible": true, "name": "wave"}),
    ];
    let user_props = BTreeMap::new();
    let rig = PuppetRig::from_mdl(&mdl, &anim_layers_json, &user_props).expect("PuppetRig::from_mdl");
    let prim = mdl.primary_submesh().expect("primary submesh");
    let verts = &prim.vertices;
    let frames = 1000usize;
    let mut blend_out = Vec::with_capacity(16);
    let mut alpha_out = Vec::with_capacity(32);
    let mut skinned_out = vec![[0.0f32; 3]; verts.len()];
    let bone_count = rig.bone_count();

    run_bench(
        "render-puppet",
        iters,
        warmup,
        (verts.len() * frames * 12) as u64,
        "frame_render::PuppetRig::evaluate_bones_std140_into + blend/alpha + 4096v LBS4 skinning x 1000 frames",
        |_| {
            let mut sum = 0.0f32;
            let mut t = 0.0f32;
            for _ in 0..frames {
                rig.evaluate_blend_weights(t, &[], &mut blend_out);
                rig.evaluate_bone_alphas(t, &[], &mut alpha_out);
                rig.evaluate_bones_std140_into(t, &[], |bytes| {
                    // Decode std140 mat4x3[bone_count] and perform LBS 4-bone skinning on all vertices.
                    let mut mats = [[0.0f32; 12]; 64];
                    let bc = bone_count.min(64);
                    for b in 0..bc {
                        let base = b * 64;
                        for col in 0..4 {
                            let cbase = base + col * 16;
                            mats[b][col * 3] = f32::from_le_bytes(bytes[cbase..cbase + 4].try_into().unwrap());
                            mats[b][col * 3 + 1] = f32::from_le_bytes(bytes[cbase + 4..cbase + 8].try_into().unwrap());
                            mats[b][col * 3 + 2] = f32::from_le_bytes(bytes[cbase + 8..cbase + 12].try_into().unwrap());
                        }
                    }
                    for (vi, v) in verts.iter().enumerate() {
                        let p = v.position;
                        let n = v.normal;
                        let mut ox = 0.0f32;
                        let mut oy = 0.0f32;
                        let mut oz = 0.0f32;
                        let mut nx = 0.0f32;
                        let mut ny = 0.0f32;
                        let mut nz = 0.0f32;
                        for k in 0..4 {
                            let w = v.blend_weights[k];
                            if w == 0.0 {
                                continue;
                            }
                            let bi = (v.blend_indices[k] as usize).min(bc - 1);
                            let m = &mats[bi];
                            ox += w * (m[0] * p[0] + m[3] * p[1] + m[6] * p[2] + m[9]);
                            oy += w * (m[1] * p[0] + m[4] * p[1] + m[7] * p[2] + m[10]);
                            oz += w * (m[2] * p[0] + m[5] * p[1] + m[8] * p[2] + m[11]);
                            nx += w * (m[0] * n[0] + m[3] * n[1] + m[6] * n[2]);
                            ny += w * (m[1] * n[0] + m[4] * n[1] + m[7] * n[2]);
                            nz += w * (m[2] * n[0] + m[5] * n[1] + m[8] * n[2]);
                        }
                        let nl = (nx * nx + ny * ny + nz * nz).sqrt();
                        if nl > 1e-6 {
                            let inv = 1.0 / nl;
                            nx *= inv;
                            ny *= inv;
                            nz *= inv;
                        }
                        skinned_out[vi] = [ox + nx * 0.0, oy + ny * 0.0, oz + nz * 0.0];
                        sum += nx * 1e-6;
                    }
                    sum += skinned_out[0][0] + skinned_out[verts.len() - 1][1];
                });
                t += 1.0 / 60.0;
            }
            (sum.abs() as f64).to_bits()
        },
    )
}

// --- 8. render-live2d ---
struct FsAssetSource;
impl AssetSource for FsAssetSource {
    fn read(&self, path: &Path) -> std::io::Result<Vec<u8>> {
        let name = path.file_name().and_then(|s| s.to_str()).unwrap_or("");
        if name == "sample.physics3.json" {
            let txt = fs::read_to_string(path)?;
            let mut v: serde_json::Value = serde_json::from_str(&txt)
                .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
            if let Some(meta) = v.get_mut("Meta").and_then(|m| m.as_object_mut()) {
                meta.entry("EffectiveForces").or_insert_with(|| {
                    serde_json::json!({
                        "Gravity": {"X": 0.0, "Y": -1.0},
                        "Wind": {"X": 0.0, "Y": 0.0}
                    })
                });
            }
            return serde_json::to_vec(&v)
                .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e));
        }
        if name == "sample.model3.json" {
            let txt = fs::read_to_string(path)?;
            let mut v: serde_json::Value = serde_json::from_str(&txt)
                .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
            if let Some(refs) = v.get_mut("FileReferences").and_then(|m| m.as_object_mut()) {
                refs.insert("Textures".to_string(), serde_json::json!([]));
                refs.remove("Motions");
            }
            return serde_json::to_vec(&v)
                .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e));
        }
        fs::read(path)
    }
}

fn bench_live2d(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let model3 = fx.join("live2d/sample.model3.json");
    let moc_len = fs::metadata(fx.join("live2d/sample.moc3"))
        .map(|m| m.len())
        .unwrap_or(0);
    let frames = 1000usize;
    let src = FsAssetSource;
    // Probe whether mocari accepts sample.model3.json (clean-room fixture).
    match load_model_runtime_from_source(&model3, &src) {
        Ok(loaded) => {
            let note = "mocari 0.4.3 (frame-render's exact dep) CPU load + apply_physics/apply_pose/update_meshes x 1000 frames (no GPU draw)";
            let _ = loaded.runtime().parameter_ids().len();
            run_bench("render-live2d", iters, warmup, moc_len, note, |_| {
                let mut model = load_model_runtime_from_source(&model3, &src).expect("mocari load");
                let rt = model.runtime_mut();
                let mut acc = 0.0f64;
                for i in 0..frames {
                    let t = i as f32 * (1.0 / 60.0);
                    rt.set_parameter_normalized_by_index(0, 0.5 + 0.4 * t.sin());
                    let _ = rt.apply_physics(1.0 / 60.0);
                    rt.apply_pose(1.0 / 60.0);
                    let _ = rt.update_meshes();
                    if let Some(mesh) = rt.meshes().first() {
                        acc += mesh.vertices().len() as f64;
                    }
                }
                acc.to_bits()
            })
        }
        Err(e) => {
            let moc_bytes = fs::read(fx.join("live2d/sample.moc3")).expect("read sample.moc3");
            let msg = format!(
                "mocari 0.4.3 section-parse fallback (model3 err: {e}); header+canvas+counts+offsets parse"
            );
            run_bench("render-live2d", iters, warmup, moc_len, &msg, |_| {
                let mut acc = moc_bytes.len() as u64;
                if let Ok(hdr) = mocari::moc3::Moc3Header::parse(&moc_bytes) {
                    acc = acc.wrapping_add(hdr.version() as u64);
                }
                if let Ok(c) = mocari::moc3::Moc3CanvasInfo::parse(&moc_bytes) {
                    acc = acc.wrapping_add(c.width() as u64);
                }
                if let Ok(o) = mocari::moc3::Moc3SectionOffsets::parse(&moc_bytes) {
                    acc = acc.wrapping_add(o.canvas_info_offset() as u64);
                }
                acc
            })
        }
    }
}

// --- 9. render-frame (4 complexity tiers, CPU-side cold load + frame step) ---
fn bench_render_frame(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let pkg_raw = fs::read(fx.join("sample.pkg")).expect("pkg");
    let mdl_raw = fs::read(fx.join("sample.mdl")).expect("mdl");
    let scene_raw = fs::read_to_string(fx.join("scene/scene.json")).expect("scene");
    let proj_raw = fs::read_to_string(fx.join("scene/project.json")).expect("proj");
    let audio_raw = fs::read(fx.join("audio/sine_peaks_48k_stereo_10s.f32")).expect("audio");
    let pcm_f32: Vec<f32> = audio_raw[..4096 * 8]
        .chunks_exact(4)
        .map(|c| f32::from_le_bytes(c.try_into().unwrap()))
        .collect();
    let (shader_pairs, headers) = load_shader_fixtures(fx);
    let scripts: Vec<String> = [
        "audio_bars.js",
        "color_oscillation.js",
        "spring_physics.js",
        "transform_oscillation.js",
    ]
    .iter()
    .map(|n| fs::read_to_string(fx.join("scripts").join(n)).expect("script"))
    .collect();
    let total_bytes = (pkg_raw.len() + mdl_raw.len() + scene_raw.len() + proj_raw.len()) as u64;
    let combos = BTreeMap::new();
    let empty_props = BTreeMap::new();
    let info = ScriptLayerInfo::default();

    run_bench(
        "render-frame",
        iters,
        warmup,
        total_bytes,
        "frame-rust CPU-only cold-load + 4-tier frame prep (pkg+scene+mdl+27 shaders+11 particles+puppet+4 scripts+audio; NO Vulkan ICD in VM so no GPU raster)",
        |_| {
            // Tier 1: cold parse pkg + scene + project + particles
            let pkg = PkgArchive::from_bytes(pkg_raw.clone()).expect("pkg");
            let doc = SceneDocument::parse_str(&sanitize_jsonc(&scene_raw)).expect("scene");
            let _proj = WallpaperProject::parse_str(&sanitize_jsonc(&proj_raw)).expect("proj");
            let mut systems = build_11_particle_systems();
            let mut acc = step_aos_systems(&mut systems, 1.0 / 60.0) as f64;

            // Tier 2: 3D/model (MDL parse)
            let mdl = MdlFile::from_bytes(&mdl_raw).expect("mdl");

            // Tier 3: multi-effect shaders + scripts
            for (_sn, v, f) in &shader_pairs {
                if let Ok((vs, fs)) = translate_we_shader_pair(v, f, &combos, |inc| {
                    let norm = inc.replace('\\', "/");
                    headers.get(&norm).or_else(|| headers.get(inc)).cloned()
                }) {
                    acc += (vs.wgsl.len() + fs.wgsl.len()) as f64 * 0.001;
                }
            }
            let mut eng = SceneScriptEngine::new((1920, 1080), &empty_props).expect("qjs");
            let mut spec = SpectrumAnalyzer::new(48_000);
            spec.push_stereo(&pcm_f32);
            let snap = spec.compute_snapshot();
            eng.begin_frame(1.0 / 60.0, 0.5, &snap, [0.5, 0.5, 0.0]);
            for (i, src) in scripts.iter().enumerate() {
                if let Ok((h, _)) = eng.compile_property(
                    &format!("L{i}.val"),
                    src,
                    None,
                    &empty_props,
                    &ScriptValue::Float(1.0),
                    &info,
                ) {
                    acc += eng.update_f32(h, 1.0) as f64;
                }
            }

            // Tier 4: puppet + audio
            let anim_layers = vec![
                serde_json::json!({"animation": 0, "blend": 1.0, "rate": 1.0, "visible": true, "name": "idle"}),
            ];
            if let Some(rig) = PuppetRig::from_mdl(&mdl, &anim_layers, &empty_props) {
                rig.evaluate_bones_std140_into(0.5, &[], |b| {
                    acc += b.len() as f64;
                });
            }
            acc += (pkg.entries().len() + doc.objects.len()) as f64;
            acc.abs().to_bits()
        },
    )
}

// --- 10. script ---
const SCRIPT_FILES: &[&str] = &[
    "audio_bars.js",
    "clock_intl.js",
    "color_oscillation.js",
    "spring_physics.js",
    "transform_oscillation.js",
];

fn bench_script(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let sources: Vec<(String, String)> = SCRIPT_FILES
        .iter()
        .map(|n| (n.to_string(), fs::read_to_string(fx.join("scripts").join(n)).expect("script")))
        .collect();
    let ticks_per_script = 2000usize; // 5 * 2000 = 10,000 ticks total!
    let empty_props = BTreeMap::new();
    let info = ScriptLayerInfo {
        name: "bench_layer".to_string(),
        visible: true,
        ..Default::default()
    };
    let mut eng = SceneScriptEngine::new((1920, 1080), &empty_props).expect("qjs");
    eng.register_layer_snapshot(&info);
    let handles: Vec<_> = sources
        .iter()
        .map(|(n, s)| {
            let init_val = match n.as_str() {
                "clock_intl.js" => ScriptValue::String(String::new()),
                "color_oscillation.js" | "transform_oscillation.js" => ScriptValue::Vec3([0.0; 3]),
                _ => ScriptValue::Float(0.0),
            };
            let (h, _) = eng
                .compile_property(&format!("{n}.v"), s, None, &empty_props, &init_val, &info)
                .unwrap_or_else(|e| panic!("compile {n}: {e:?}"));
            (n.clone(), h)
        })
        .collect();
    let mut spec = SpectrumAnalyzer::new(48_000);
    let tone: Vec<f32> = (0..4096)
        .map(|i| ((i as f32) * 0.05).sin() * 0.5)
        .collect();
    spec.push_stereo(&tone);
    let snap = spec.compute_snapshot();

    run_bench(
        "script",
        iters,
        warmup,
        (SCRIPT_FILES.len() * ticks_per_script) as u64,
        "frame_script::SceneScriptEngine (rquickjs 0.15.0) 10,000 ticks (2000 x 5 scripts incl. Intl.DateTimeFormat)",
        |_| {
            let mut acc = 0.0f64;
            let mut slen = 0u64;
            for t in 0..ticks_per_script {
                let rt = t as f32 * (1.0 / 60.0);
                eng.begin_frame(1.0 / 60.0, rt, &snap, [0.5 + 0.2 * rt.sin(), 0.5, 0.0]);
                for (name, h) in &handles {
                    match name.as_str() {
                        "clock_intl.js" => {
                            let s = eng.update_string(*h, "");
                            slen += s.len() as u64;
                        }
                        "color_oscillation.js" | "transform_oscillation.js" => {
                            let v = eng.update_vec3(*h, [0.0; 3]);
                            acc += (v[0] + v[1] + v[2]) as f64;
                        }
                        _ => {
                            acc += eng.update_f32(*h, 1.0) as f64;
                        }
                    }
                }
            }
            (acc.abs() as u64).wrapping_add(slen)
        },
    )
}

// --- 11. audio ---
fn bench_audio(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let raw = fs::read(fx.join("audio/sine_peaks_48k_stereo_10s.f32")).expect("read audio");
    let samples: Vec<f32> = raw
        .chunks_exact(4)
        .map(|c| f32::from_le_bytes(c.try_into().unwrap()))
        .collect();
    let hop_samples = 2048 * 2; // 2048 stereo frames per step (234 steps across 10s = 480,000 frames)
    let raw_len = raw.len() as u64;
    let mut sa = SpectrumAnalyzer::new(48_000);
    run_bench(
        "audio",
        iters,
        warmup,
        raw_len,
        "frame_audio::SpectrumAnalyzer 2048-pt FFT + 64-band log spectrum over 10s 48kHz stereo PCM (steady-state)",
        |_| {
            let mut sum = 0.0f64;
            for chunk in samples.chunks_exact(hop_samples) {
                sa.push_stereo(chunk);
                let snap = sa.compute_snapshot();
                sum += snap.left_64[10] as f64 + snap.right_64[20] as f64 + snap.peak as f64;
            }
            sum.to_bits()
        },
    )
}

// --- 12. desktop-ui-web-video ---
#[derive(Deserialize)]
struct LibItem {
    id: String,
    title: String,
    #[serde(rename = "type")]
    item_type: String,
    #[allow(dead_code)]
    source: String,
    tags: Vec<String>,
}

fn bench_duwv(fx: &Path, iters: u64, warmup: u64) -> BenchResult {
    let lib_raw = fs::read_to_string(fx.join("ui/library_500.json")).expect("library_500.json");
    let lib_bytes = lib_raw.len() as u64;
    let monitors_a = vec![
        MonitorInfo {
            device_name: "\\\\.\\DISPLAY1".to_string(),
            handle: 1,
            bounds: PixelRect { left: 0, top: 0, right: 2560, bottom: 1440 },
            work_area: PixelRect { left: 0, top: 0, right: 2560, bottom: 1392 },
            dpi_x: 120,
            dpi_y: 120,
            is_primary: true,
        },
        MonitorInfo {
            device_name: "\\\\.\\DISPLAY2".to_string(),
            handle: 2,
            bounds: PixelRect { left: 2560, top: 0, right: 4480, bottom: 1080 },
            work_area: PixelRect { left: 2560, top: 0, right: 4480, bottom: 1032 },
            dpi_x: 96,
            dpi_y: 96,
            is_primary: false,
        },
    ];
    let monitors_b = vec![monitors_a[0].clone()];
    let policy = PausePolicy {
        pause_on_fullscreen: true,
        pause_on_maximized: true,
        fullscreen_scope: FullscreenPauseScope::PerMonitor,
        pause_on_battery_saver: true,
        pause_on_battery: false,
        pause_on_session_lock: true,
        fullscreen_tolerance_px: 2,
        app_rules: vec![
            AppPauseRule { exe_name: "obs64.exe".into(), behavior: AppRuleBehavior::KeepRunning },
            AppPauseRule { exe_name: "game.exe".into(), behavior: AppRuleBehavior::Pause },
        ],
    };
    let signals = PauseSignals {
        session_locked: false,
        battery_saver_active: false,
        on_battery_power: false,
        exclusive_fullscreen: false,
        foreground_window: Some((1, PixelRect { left: 0, top: 0, right: 2560, bottom: 1440 })),
        foreground_exe: Some("game.exe".into()),
        maximized_monitors: vec![2],
    };
    let mut audio_128 = [0.0f32; 128];
    for (i, v) in audio_128.iter_mut().enumerate() {
        *v = (i as f32 * 0.13).sin().abs() * 0.8;
    }

    run_bench(
        "desktop-ui-web-video",
        iters,
        warmup,
        lib_bytes,
        "frame_desktop_host pause+topology + frame_ui i18n + library_500 filter/sort/select + frame_web audio/url + frame_video scaling",
        |_| {
            let mut acc = 0u64;
            // Desktop: 100 pause evals + topology diff
            for _ in 0..100 {
                let st = evaluate_pause_states(&monitors_a, &signals, &policy);
                acc += st.len() as u64;
            }
            let diff = MonitorTopologyDiff::compute(&monitors_a, &monitors_b);
            acc += if diff.is_empty() { 0 } else { 1 };

            // UI: parse + filter + sort + O(1) select on 500-item library + i18n lookups
            let val: Value = serde_json::from_str(&lib_raw).expect("lib json");
            let items: Vec<LibItem> = if let Some(arr) = val.get("items").cloned() {
                serde_json::from_value(arr).unwrap_or_default()
            } else {
                serde_json::from_value(val).unwrap_or_default()
            };
            let mut filtered: Vec<&LibItem> = items
                .iter()
                .filter(|it| it.item_type == "scene" || it.tags.iter().any(|t| t == "cyberpunk"))
                .collect();
            filtered.sort_by(|a, b| a.title.cmp(&b.title));
            acc += filtered.len() as u64;
            if let Some(first) = filtered.first() {
                acc += fnv1a_bytes(first.id.as_bytes()) & 0xff;
            }
            for lang in ["en", "tr", "es", "ar", "zh-CN"] {
                if let Some(s) = ui_tr(lang, "nav_library") {
                    acc += s.len() as u64;
                }
            }

            // Web: audio dispatch framing + URL decode + mime guess
            for _ in 0..10 {
                let js = build_audio_dispatch_js(&audio_128);
                acc += js.len() as u64;
            }
            let dec = percent_decode("assets/my%20wallpaper%20%281%29.html");
            let url = "frame-wp://localhost/index.html";
            let mime = guess_mime_type(Path::new(&dec));
            acc += (dec.len() + url.len() + mime.len()) as u64;

            // Video: scaling rect calc across modes
            for m in [
                VideoScaleMode::Stretch,
                VideoScaleMode::Center,
                VideoScaleMode::Fit,
                VideoScaleMode::Fill,
            ] {
                let (x, y, w, h) = m.compute_dest_rect(1920, 1080, 2560, 1080);
                acc += (x.unsigned_abs() + y.unsigned_abs() + w + h) as u64;
            }
            acc
        },
    )
}

fn default_iters(name: &str) -> (u64, u64) {
    match name {
        "pkg" => (200, 10),
        "pkg-tex" => (30, 5),
        "pkg-mdl" => (300, 20),
        "scene" => (300, 20),
        "shader-cold" => (15, 2),
        "shader-cache" => (40, 5),
        "render-particles" => (30, 5),
        "render-puppet" => (15, 2),
        "render-live2d" => (50, 5),
        "render-frame" => (15, 2),
        "script" => (15, 2),
        "audio" => (40, 5),
        "desktop-ui-web-video" => (100, 10),
        _ => (20, 2),
    }
}

fn run_one(name: &str, fx: &Path, iters_opt: Option<u64>, warmup_opt: Option<u64>) -> BenchResult {
    let (di, dw) = default_iters(name);
    let iters = iters_opt.unwrap_or(di);
    let warmup = warmup_opt.unwrap_or(dw);
    match name {
        "pkg" => bench_pkg(fx, iters, warmup),
        "pkg-tex" => bench_pkg_tex(fx, iters, warmup),
        "pkg-mdl" => bench_pkg_mdl(fx, iters, warmup),
        "scene" => bench_scene(fx, iters, warmup),
        "shader-cold" => bench_shader(fx, iters, warmup, true),
        "shader-cache" => bench_shader(fx, iters, warmup, false),
        "render-particles" => bench_particles(iters, warmup),
        "render-puppet" => bench_puppet(fx, iters, warmup),
        "render-live2d" => bench_live2d(fx, iters, warmup),
        "render-frame" => bench_render_frame(fx, iters, warmup),
        "script" => bench_script(fx, iters, warmup),
        "audio" => bench_audio(fx, iters, warmup),
        "desktop-ui-web-video" => bench_duwv(fx, iters, warmup),
        other => panic!("unknown benchmark: {other}"),
    }
}

const ALL_BENCHES: &[&str] = &[
    "pkg",
    "pkg-tex",
    "pkg-mdl",
    "scene",
    "shader-cold",
    "shader-cache",
    "render-particles",
    "render-puppet",
    "render-live2d",
    "render-frame",
    "script",
    "audio",
    "desktop-ui-web-video",
];

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 2 {
        eprintln!("usage: rust-harness <bench|all|list> [--iters N] [--warmup W] [--fixture-dir PATH]");
        std::process::exit(2);
    }
    let cmd = args[1].as_str();
    if cmd == "list" {
        for b in ALL_BENCHES {
            println!("{b}");
        }
        return;
    }
    let mut iters_opt = None;
    let mut warmup_opt = None;
    let mut fx = PathBuf::from("/home/antigravity/frame-blood/bench/fixtures/data");
    let mut i = 2;
    while i < args.len() {
        match args[i].as_str() {
            "--iters" if i + 1 < args.len() => {
                iters_opt = args[i + 1].parse().ok();
                i += 2;
            }
            "--warmup" if i + 1 < args.len() => {
                warmup_opt = args[i + 1].parse().ok();
                i += 2;
            }
            "--fixture-dir" if i + 1 < args.len() => {
                fx = PathBuf::from(&args[i + 1]);
                i += 2;
            }
            _ => {
                i += 1;
            }
        }
    }
    if cmd == "all" {
        print!("[");
        for (idx, b) in ALL_BENCHES.iter().enumerate() {
            if idx > 0 {
                print!(",");
            }
            print!("{}", run_one(b, &fx, iters_opt, warmup_opt).to_json());
        }
        println!("]");
    } else {
        println!("{}", run_one(cmd, &fx, iters_opt, warmup_opt).to_json());
    }
}
