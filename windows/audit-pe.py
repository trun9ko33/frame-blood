#!/usr/bin/env python3
"""Run morluto/rea + PE32+ section/zero-bloat/import/marker audit on frame-blood Win64 EXEs."""
from __future__ import annotations

import json
import pathlib
import re
import struct
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
DIST_DIR = REPO_ROOT / "dist" / "windows-x64"
AUDIT_DIR = REPO_ROOT / "windows" / "rea-pe-audit"
REA_BIN = pathlib.Path("/home/antigravity/.npm/_npx/af752b90495482d7/node_modules/.bin/rea")
OBJDUMP = "llvm-objdump-18"

RUST_BASELINES = {
    "frame-rust.exe": pathlib.Path("/home/antigravity/re-workspace/releases/win64/frame-rust.exe"),
    "frame-tools.exe": pathlib.Path("/home/antigravity/re-workspace/releases/win64/bin/frame-tools.exe"),
    "libmpv-2.dll": pathlib.Path("/home/antigravity/re-workspace/releases/win64/bin/libmpv-2.dll"),
}

BLOAT_MARKERS = [
    "libmpv", "mpv_", "WebView2Loader", "wgpu", "naga", "rquickjs", "quickjs",
    "rustls", "mocari", "tracing", "serde", "libbluray", "Java_org_videolan",
    "libavcodec", "svtav1", "libvpx", "shaderc", "SPIRV-Tools", "gnutls", "mbedtls",
]

TARGETS = [
    ("tools", DIST_DIR / "frame-blood-tools.exe"),
    ("worker", DIST_DIR / "frame-blood-worker.exe"),
    ("ui", DIST_DIR / "frame-blood-ui.exe"),
]


def parse_pe_sections(path: pathlib.Path) -> dict:
    data = path.read_bytes()
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[pe_off:pe_off + 4] == b"PE\x00\x00", f"{path}: invalid PE signature"
    machine, num_sec, _ts, _sym_ptr, _num_sym, opt_sz, chars = struct.unpack_from(
        "<HHIIIHH", data, pe_off + 4
    )
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    subsystem = struct.unpack_from("<H", data, opt_off + 68)[0]
    dll_chars = struct.unpack_from("<H", data, opt_off + 70)[0]
    sec_off = opt_off + opt_sz
    sections = {}
    for i in range(num_sec):
        off = sec_off + i * 40
        raw_name = data[off:off + 8].split(b"\x00", 1)[0].decode("ascii", "replace")
        vsize, rva, raw_size, raw_ptr = struct.unpack_from("<IIII", data, off + 8)
        sec_bytes = data[raw_ptr:raw_ptr + raw_size] if raw_size > 0 else b""
        zeros = sec_bytes.count(0)
        zero_pct = (zeros * 100.0 / raw_size) if raw_size > 0 else 0.0
        sections[raw_name] = {
            "vsize": vsize,
            "rva": rva,
            "raw_size": raw_size,
            "zero_bytes": zeros,
            "zero_pct": round(zero_pct, 2),
        }
    return {
        "bytes": len(data),
        "machine": hex(machine),
        "pe_magic": hex(magic),
        "subsystem": "WINDOWS" if subsystem == 2 else ("CONSOLE" if subsystem == 3 else str(subsystem)),
        "dll_chars": hex(dll_chars),
        "num_sections": num_sec,
        "sections": sections,
    }


def parse_objdump_imports(path: pathlib.Path) -> list[str]:
    out = subprocess.check_output([OBJDUMP, "-p", str(path)], text=True, errors="replace")
    return re.findall(r"DLL Name:\s+(\S+)", out)


def count_markers(path: pathlib.Path) -> dict[str, int]:
    low = path.read_bytes().lower()
    return {m: low.count(m.lower().encode("ascii")) for m in BLOAT_MARKERS}


def run_rea(prefix: str, exe: pathlib.Path, include_exports: bool) -> dict[str, str]:
    AUDIT_DIR.mkdir(parents=True, exist_ok=True)
    cmds = [
        ("artifact", ["inspect-artifact", str(exe), "--json"]),
        ("hardening", ["inspect-binary-hardening", str(exe), "--json"]),
        ("entropy", ["inspect-byte-entropy", str(exe), "--json"]),
        ("imports", ["inspect-pe-imports", str(exe), "--detail", "complete", "--json"]),
        ("loadconfig", ["inspect-pe-load-config", str(exe), "--json"]),
        ("overlay", ["inspect-pe-overlay", str(exe), "--json"]),
        ("resources", ["inspect-pe-resources", str(exe), "--detail", "complete", "--json"]),
        ("unwind", ["inspect-pe-unwind-ranges", str(exe), "--json"]),
    ]
    if include_exports:
        cmds.append(("exports", ["inspect-native-exports", str(exe), "--json"]))

    results = {}
    for suffix, args in cmds:
        out_path = AUDIT_DIR / f"rea-fb-{prefix}-{suffix}.json"
        proc = subprocess.run([str(REA_BIN), *args], capture_output=True, text=True)
        out_path.write_text(proc.stdout)
        (AUDIT_DIR / f"rea-fb-{prefix}-{suffix}.stderr").write_text(proc.stderr)
        results[suffix] = "ok" if proc.returncode == 0 else f"exit-{proc.returncode}"
    return results


def summarize_rea(prefix: str) -> dict:
    summary = {}
    art = AUDIT_DIR / f"rea-fb-{prefix}-artifact.json"
    if art.exists():
        try:
            d = json.loads(art.read_text())
            summary["sha256"] = d["subject"]["identity"]["sha256"]
        except Exception:
            pass
    ent = AUDIT_DIR / f"rea-fb-{prefix}-entropy.json"
    if ent.exists():
        try:
            d = json.loads(ent.read_text())
            nr = d.get("normalized_result", {})
            summary["entropy"] = nr.get("overall", {}).get("entropy_bits_per_byte") or nr.get("entropy")
        except Exception:
            pass
    imp = AUDIT_DIR / f"rea-fb-{prefix}-imports.json"
    if imp.exists():
        try:
            d = json.loads(imp.read_text())
            nr = d.get("normalized_result", {})
            imgs = nr.get("images", [{}])
            mods = imgs[0].get("modules", []) if imgs else []
            summary["dll_count"] = len(mods)
            summary["func_count"] = sum(len(m.get("imports", [])) for m in mods)
            summary["dlls"] = [m.get("name") for m in mods]
        except Exception:
            pass
    hard = AUDIT_DIR / f"rea-fb-{prefix}-hardening.json"
    if hard.exists():
        try:
            d = json.loads(hard.read_text())
            rows = d["normalized_result"]["images"][0]["rows"]
            summary["hardening"] = {r["property"]: r["state"] for r in rows}
        except Exception:
            pass
    unw = AUDIT_DIR / f"rea-fb-{prefix}-unwind.json"
    if unw.exists():
        try:
            d = json.loads(unw.read_text())
            nr = d.get("normalized_result", {})
            imgs = nr.get("images", [{}])
            summary["pdata_funcs"] = imgs[0].get("entry_count") if imgs else None
        except Exception:
            pass
    exp = AUDIT_DIR / f"rea-fb-{prefix}-exports.json"
    if exp.exists():
        try:
            d = json.loads(exp.read_text())
            nr = d.get("normalized_result", {})
            summary["exports_raw"] = nr.get("export_count")
            if "images" in nr and nr["images"]:
                summary["exports"] = [e.get("name") for e in nr["images"][0].get("exports", [])]
        except Exception:
            pass
    return summary


def main() -> int:
    if not REA_BIN.exists():
        print(f"error: REA binary not found at {REA_BIN}", file=sys.stderr)
        return 1

    report = {"frame_blood": {}, "frame_rust_baseline": {}}
    for role, exe in TARGETS:
        if not exe.exists():
            print(f"error: missing {exe}", file=sys.stderr)
            return 1
        print(f"==> Auditing {exe.name} ({exe.stat().st_size:,} B)")
        pe = parse_pe_sections(exe)
        dlls = parse_objdump_imports(exe)
        low_dlls = [d.lower() for d in dlls]
        dup_dlls = sorted({d for d in low_dlls if low_dlls.count(d) > 1})
        rea_status = run_rea(role, exe, include_exports=(role in ("worker", "ui")))
        rea_sum = summarize_rea(role)
        markers = count_markers(exe)
        report["frame_blood"][exe.name] = {
            "pe": pe,
            "objdump_dlls": dlls,
            "dup_case_dlls": dup_dlls,
            "rea_status": rea_status,
            "rea_summary": rea_sum,
            "markers": markers,
        }

    for name, path in RUST_BASELINES.items():
        if path.exists():
            pe = parse_pe_sections(path)
            dlls = parse_objdump_imports(path)
            low_dlls = [d.lower() for d in dlls]
            dup_dlls = sorted({d for d in low_dlls if low_dlls.count(d) > 1})
            report["frame_rust_baseline"][name] = {
                "pe": pe,
                "objdump_dlls": dlls,
                "dup_case_dlls": dup_dlls,
            }

    out_summary = AUDIT_DIR / "pe-audit-summary.json"
    out_summary.write_text(json.dumps(report, indent=2) + "\n")
    print(f"\nSaved combined audit summary to {out_summary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
