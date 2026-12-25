#!/usr/bin/env python3
r"""Live video wallpaper CPU / RAM / GPU benchmark: frame-blood vs frame-rust.

Samples per-PID:
  * CPU: GetProcessTimes (user + kernel), reported as ms per wall-clock second
  * RAM: WorkingSetSize, PrivateUsage (GetProcessMemoryInfo)
  * GPU: '\GPU Engine(pid_*)\Utilization Percentage' summed over all engines
  * VRAM: '\GPU Process Memory(pid_*)\Dedicated Usage' summed over adapters

Runs interleaved A/B/A/B paired rounds on the exact same 1080p H.264 fixtures.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import statistics
import subprocess
import sys
import threading
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FB_WORKER = os.path.join(ROOT, "dist", "windows-x64", "frame-blood-worker.exe")
FR_TOOLS = os.path.join(ROOT, "..", "frame-rust-bin", "bin", "frame-tools.exe")
VIDEO_30 = os.path.join(ROOT, "bench", "fixtures", "data", "video", "clip_1080p30.mp4")
VIDEO_60 = os.path.join(ROOT, "bench", "fixtures", "data", "video", "clip_1080p60.mp4")

# --- Win32 process accounting ------------------------------------------------

class FILETIME(ctypes.Structure):
    _fields_ = [("dwLowDateTime", wintypes.DWORD), ("dwHighDateTime", wintypes.DWORD)]


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]


k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
k32.GetProcessTimes.argtypes = [wintypes.HANDLE, ctypes.POINTER(FILETIME), ctypes.POINTER(FILETIME),
                                ctypes.POINTER(FILETIME), ctypes.POINTER(FILETIME)]
k32.GetProcessTimes.restype = wintypes.BOOL
psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS_EX),
                                       wintypes.DWORD]
psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenProcess.restype = wintypes.HANDLE


def ft_to_us(ft: FILETIME) -> int:
    return (ft.dwHighDateTime << 32) | ft.dwLowDateTime


def read_proc(pid: int) -> dict | None:
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return None
    try:
        c, e, k, u = FILETIME(), FILETIME(), FILETIME(), FILETIME()
        for _ in range(4):
            if k32.GetProcessTimes(h, ctypes.byref(c), ctypes.byref(e),
                                   ctypes.byref(k), ctypes.byref(u)):
                break
            time.sleep(0.005)
        else:
            return None
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(pmc)
        ok = psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb)
        return {
            "cpu_us": ft_to_us(k) + ft_to_us(u),
            "ws": pmc.WorkingSetSize if ok else 0,
            "priv": pmc.PrivateUsage if ok else 0,
            "peak_ws": pmc.PeakWorkingSetSize if ok else 0,
        }
    finally:
        k32.CloseHandle(h)


# --- GPU PDH counter sampling ------------------------------------------------

PS_SCRIPT = r"""
$TargetPid = __PID__
$samples = @()
$eng = Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 1 -ErrorAction SilentlyContinue
if ($eng) {
  foreach ($s in $eng.CounterSamples) {
    if ($s.Path -match "pid_$TargetPid") { $samples += [double]$s.CookedValue }
  }
}
$mem = Get-Counter '\GPU Process Memory(*)\Dedicated Usage' -SampleInterval 1 -MaxSamples 1 -ErrorAction SilentlyContinue
$vram = 0.0
if ($mem) {
  foreach ($s in $mem.CounterSamples) {
    if ($s.Path -match "pid_$TargetPid") { $vram += [double]$s.CookedValue }
  }
}
[pscustomobject]@{ gpu_pct = ($samples | Measure-Object -Sum).Sum; vram_bytes = $vram } | ConvertTo-Json -Compress
"""


class GpuSampler:
    def __init__(self, pid: int, interval: float = 1.0):
        self.pid = pid
        self.interval = interval
        self.stop = threading.Event()
        self.gpu: list[float] = []
        self.vram: list[float] = []
        self.thread = threading.Thread(target=self._run, daemon=True)

    def start(self):
        self.thread.start()

    def _run(self):
        while not self.stop.is_set():
            try:
                out = subprocess.check_output(
                    ["powershell", "-NoProfile", "-Command", PS_SCRIPT.replace("__PID__", str(self.pid))],
                    text=True, stderr=subprocess.DEVNULL, timeout=8)
                d = json.loads(out.strip())
                self.gpu.append(float(d.get("gpu_pct") or 0.0))
                self.vram.append(float(d.get("vram_bytes") or 0.0))
            except Exception:
                pass
            self.stop.wait(self.interval)

    def finish(self) -> dict:
        self.stop.set()
        self.thread.join(timeout=10)
        return {
            "gpu_pct_p50": round(statistics.median(self.gpu), 3) if self.gpu else 0.0,
            "gpu_pct_max": round(max(self.gpu), 3) if self.gpu else 0.0,
            "vram_mb_p50": round(statistics.median(self.vram) / 1048576.0, 2) if self.vram else 0.0,
            "vram_mb_max": round(max(self.vram) / 1048576.0, 2) if self.vram else 0.0,
            "gpu_samples": len(self.gpu),
        }


def measure(label: str, exe: str, args: list[str], warmup: float, duration: float) -> dict:
    proc = subprocess.Popen([exe] + args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(warmup)
        a = read_proc(proc.pid)
        sampler = GpuSampler(proc.pid)
        sampler.start()
        ws, priv = [], []
        t_end = time.monotonic() + duration
        while time.monotonic() < t_end and proc.poll() is None:
            r = read_proc(proc.pid)
            if r:
                ws.append(r["ws"])
                priv.append(r["priv"])
            time.sleep(0.1)
        b = read_proc(proc.pid)
        gpu = sampler.finish()
        # FILETIME ticks are 100 ns => 1 ms = 10_000 ticks.
        cpu_ms_per_s = ((b["cpu_us"] - a["cpu_us"]) / 10000.0) / duration if a and b else 0.0
        return {
            "label": label,
            "exe": os.path.basename(exe),
            "alive": proc.poll() is None,
            "cpu_ms_per_sec": round(cpu_ms_per_s, 2),
            "cpu_pct_1core": round(cpu_ms_per_s / 10.0, 2),
            "ws_mb_p50": round(statistics.median(ws) / 1048576.0, 2) if ws else 0.0,
            "priv_mb_p50": round(statistics.median(priv) / 1048576.0, 2) if priv else 0.0,
            "peak_ws_mb": round((b["peak_ws"] if b else 0) / 1048576.0, 2),
            **gpu,
        }
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--video", default=VIDEO_30)
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--duration", type=float, default=10.0)
    ap.add_argument("--warmup", type=float, default=3.0)
    ap.add_argument("--repeats", type=int, default=3)
    ap.add_argument("--fb-worker", default=FB_WORKER)
    ap.add_argument("--fr-tools", default=FR_TOOLS)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    fb_args = [args.video, "--fps", str(args.fps), "--seconds", "60", "--no-pause", "--no-tray"]
    # --synthetic pins frame-rust to 1x 1920x1080 monitor, matching frame-blood's 1 window.
    fr_args = ["run-video", args.video, "--fps", str(args.fps), "--seconds", "60",
               "--no-pause", "--synthetic"]

    results = []
    for r in range(args.repeats):
        order = [("fb", args.fb_worker, fb_args), ("fr", args.fr_tools, fr_args)]
        if r % 2:
            order.reverse()
        for tag, exe, cmd in order:
            if not os.path.exists(exe):
                print(f"skip missing {exe}")
                continue
            m = measure(f"{tag}-r{r}", exe, cmd, args.warmup, args.duration)
            results.append(m)
            print(json.dumps(m), flush=True)

    def pick(prefix, key):
        vals = [m[key] for m in results if m["label"].startswith(prefix)]
        return statistics.median(vals) if vals else 0.0

    summary = {}
    for key in ("cpu_ms_per_sec", "ws_mb_p50", "priv_mb_p50", "gpu_pct_p50", "vram_mb_p50"):
        fb, fr = pick("fb", key), pick("fr", key)
        summary[key] = {
            "frame_blood": fb,
            "frame_rust": fr,
            "ratio_x": round(fr / fb, 2) if fb > 0 else None,
        }
    report = {"video": os.path.basename(args.video), "fps": args.fps, "samples": results, "summary": summary}
    print("\n=== SUMMARY (higher ratio_x = frame-blood better) ===")
    for k, v in summary.items():
        print(f"  {k:18s}: fb={v['frame_blood']:8.2f}  fr={v['frame_rust']:8.2f}  ratio={v['ratio_x']}")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)


if __name__ == "__main__":
    main()
