#!/usr/bin/env python3
"""Deterministic multi-scale fixture generator for frame-blood benchmarks and parser tests.

All assets are synthesized purely from math and clean-room format specs (zero external
Wallpaper Engine, Live2D, or Steam assets). Zero third-party Python dependencies required.
"""

from __future__ import annotations

import json
import shutil
import subprocess
import math
import os
import random
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DATA = ROOT / "data"

SEED = 0xF8A3_B100_D202_6001


# ---------------------------------------------------------------------------
# Pure-Python LZ4 raw block encoder (compatible with lz4_flex::block::decompress)
# ---------------------------------------------------------------------------

def lz4_compress_block(src: bytes) -> bytes:
    """Deterministic raw LZ4 block compressor (no frame header, hash-table matching)."""
    n = len(src)
    if n == 0:
        return b""
    out = bytearray()
    ht = {}
    anchor = 0
    ip = 0
    min_match = 4
    limit = n - 12  # LZ4 spec requires last 5 bytes as literals and match limit n-12

    def emit_len(val: int) -> None:
        while val >= 255:
            out.append(255)
            val -= 255
        out.append(val)

    def emit_literals(start: int, end: int, match_len_minus_4: int | None) -> None:
        lit_len = end - start
        tok_lit = 15 if lit_len >= 15 else lit_len
        if match_len_minus_4 is None:
            tok_mat = 0
        else:
            tok_mat = 15 if match_len_minus_4 >= 15 else match_len_minus_4
        out.append((tok_lit << 4) | tok_mat)
        if lit_len >= 15:
            emit_len(lit_len - 15)
        out.extend(src[start:end])

    while ip < limit:
        seq = src[ip:ip + 4]
        ref = ht.get(seq)
        ht[seq] = ip
        if ref is not None and ip - ref <= 65535 and src[ref:ref + 4] == seq:
            # Extend match
            ml = min_match
            max_ml = n - 5 - ip
            while ml < max_ml and src[ref + ml] == src[ip + ml]:
                ml += 1
            emit_literals(anchor, ip, ml - 4)
            offset = ip - ref
            out.append(offset & 0xFF)
            out.append((offset >> 8) & 0xFF)
            if ml - 4 >= 15:
                emit_len(ml - 4 - 15)
            ip += ml
            anchor = ip
            if ip < limit:
                ht[src[ip - 2:ip + 2]] = ip - 2
        else:
            ip += 1

    emit_literals(anchor, n, None)
    return bytes(out)


# ---------------------------------------------------------------------------
# DXT1/BC1, DXT3/BC2, DXT5/BC3 deterministic block encoders
# ---------------------------------------------------------------------------

def _rgb_to_565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _565_to_rgb(c: int) -> tuple[int, int, int]:
    r5 = (c >> 11) & 0x1F
    g6 = (c >> 5) & 0x3F
    b5 = c & 0x1F
    return ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))


def _encode_color_block(pixels: list[tuple[int, int, int, int]]) -> bytes:
    """Fast 4-color RGB565 endpoint encoder (forces c0 >= c1 for opaque mode)."""
    min_r = min(p[0] for p in pixels)
    min_g = min(p[1] for p in pixels)
    min_b = min(p[2] for p in pixels)
    max_r = max(p[0] for p in pixels)
    max_g = max(p[1] for p in pixels)
    max_b = max(p[2] for p in pixels)
    c0 = _rgb_to_565(max_r, max_g, max_b)
    c1 = _rgb_to_565(min_r, min_g, min_b)
    if c0 < c1:
        c0, c1 = c1, c0
    r0, g0, b0 = _565_to_rgb(c0)
    r1, g1, b1 = _565_to_rgb(c1)
    if c0 > c1:
        pal = [
            (r0, g0, b0),
            (r1, g1, b1),
            ((2 * r0 + r1 + 1) // 3, (2 * g0 + g1 + 1) // 3, (2 * b0 + b1 + 1) // 3),
            ((r0 + 2 * r1 + 1) // 3, (g0 + 2 * g1 + 1) // 3, (b0 + 2 * b1 + 1) // 3),
        ]
    else:
        pal = [(r0, g0, b0), (r1, g1, b1), (r0, g0, b0), (r0, g0, b0)]
    bits = 0
    for idx, (r, g, b, _) in enumerate(pixels):
        best_i = 0
        best_d = 1 << 30
        for pi, (pr, pg, pb) in enumerate(pal):
            d = (r - pr) ** 2 + (g - pg) ** 2 + (b - pb) ** 2
            if d < best_d:
                best_d = d
                best_i = pi
        bits |= best_i << (idx * 2)
    return struct.pack("<HHI", c0, c1, bits)


def encode_dxt1(rgba: bytes, w: int, h: int) -> bytes:
    bw = (w + 3) // 4
    bh = (h + 3) // 4
    out = bytearray(bw * bh * 8)
    off = 0
    for by in range(bh):
        for bx in range(bw):
            block = []
            for py in range(4):
                y = min(by * 4 + py, h - 1)
                row = y * w * 4
                for px in range(4):
                    x = min(bx * 4 + px, w - 1)
                    i = row + x * 4
                    block.append((rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]))
            out[off:off + 8] = _encode_color_block(block)
            off += 8
    return bytes(out)


def encode_dxt3(rgba: bytes, w: int, h: int) -> bytes:
    bw = (w + 3) // 4
    bh = (h + 3) // 4
    out = bytearray(bw * bh * 16)
    off = 0
    for by in range(bh):
        for bx in range(bw):
            block = []
            alpha_bits = 0
            for py in range(4):
                y = min(by * 4 + py, h - 1)
                row = y * w * 4
                for px in range(4):
                    x = min(bx * 4 + px, w - 1)
                    i = row + x * 4
                    a = rgba[i + 3]
                    a4 = (a + 8) // 17
                    if a4 > 15:
                        a4 = 15
                    alpha_bits |= a4 << ((py * 4 + px) * 4)
                    block.append((rgba[i], rgba[i + 1], rgba[i + 2], a))
            out[off:off + 8] = struct.pack("<Q", alpha_bits)
            out[off + 8:off + 16] = _encode_color_block(block)
            off += 16
    return bytes(out)


def encode_dxt5(rgba: bytes, w: int, h: int) -> bytes:
    bw = (w + 3) // 4
    bh = (h + 3) // 4
    out = bytearray(bw * bh * 16)
    off = 0
    for by in range(bh):
        for bx in range(bw):
            block = []
            alphas = []
            for py in range(4):
                y = min(by * 4 + py, h - 1)
                row = y * w * 4
                for px in range(4):
                    x = min(bx * 4 + px, w - 1)
                    i = row + x * 4
                    a = rgba[i + 3]
                    alphas.append(a)
                    block.append((rgba[i], rgba[i + 1], rgba[i + 2], a))
            a0 = max(alphas)
            a1 = min(alphas)
            if a0 == a1:
                if a0 < 255:
                    a0_hdr, a1_hdr = a0 + 1, a0
                    idx_bits = 0
                    for idx in range(16):
                        idx_bits |= 1 << (idx * 3)
                else:
                    a0_hdr, a1_hdr = 255, 0
                    idx_bits = 0
            else:
                a0_hdr, a1_hdr = a0, a1
                pal = [a0, a1] + [((7 - k) * a0 + k * a1 + 3) // 7 for k in range(1, 7)]
                idx_bits = 0
                for idx, a in enumerate(alphas):
                    best_i = 0
                    best_d = 999
                    for k in range(8):
                        d = pal[k] - a
                        if d < 0:
                            d = -d
                        if d < best_d:
                            best_d = d
                            best_i = k
                    idx_bits |= best_i << (idx * 3)
            out[off] = a0_hdr
            out[off + 1] = a1_hdr
            out[off + 2:off + 8] = idx_bits.to_bytes(6, "little")
            out[off + 8:off + 16] = _encode_color_block(block)
            off += 16
    return bytes(out)


def make_gradient_rgba(w: int, h: int, seed: int = 0) -> bytes:
    """Fast procedural RGBA8888 test image with smooth gradients & repeating tiles."""
    buf = bytearray(w * h * 4)
    # Build row x-LUTs so 1024x1024 / 2048x2048 generation takes milliseconds
    row_bytes = bytearray(w * 4)
    for y in range(h):
        gy = (y * 255) // max(h - 1, 1)
        band = ((y >> 5) & 1) * 24
        for x in range(w):
            gx = (x * 255) // max(w - 1, 1)
            chk = (((x >> 5) + (y >> 5)) & 1) * 18
            i = x * 4
            row_bytes[i] = (gx + seed * 17 + band) & 0xFF
            row_bytes[i + 1] = (gy + seed * 31 + chk) & 0xFF
            row_bytes[i + 2] = ((gx ^ gy) + seed * 53) & 0xFF
            row_bytes[i + 3] = (200 + ((x + y) & 0x37)) & 0xFF
    for y in range(h):
        off = y * w * 4
        # Keep rows identical in blocks to compress nicely while still varying smoothly
        buf[off:off + w * 4] = row_bytes
    return bytes(buf)


def make_pattern_rgba(w: int, h: int, phase: int = 0) -> bytes:
    """Generates a deterministic 2D-varying RGBA8888 texture (for mip/DXT realism)."""
    buf = bytearray(w * h * 4)
    for y in range(h):
        v = (y * 255) // max(h - 1, 1)
        cell_y = (y >> 4) & 3
        row_off = y * w * 4
        for x in range(w):
            u = (x * 255) // max(w - 1, 1)
            cell = ((x >> 4) + cell_y + phase) & 3
            tint = cell * 40
            i = row_off + x * 4
            buf[i] = min(255, (u + tint) & 0xFF)
            buf[i + 1] = min(255, (v + (phase * 29)) & 0xFF)
            buf[i + 2] = min(255, ((u + v) >> 1) + (cell * 20))
            buf[i + 3] = 255 if ((x >> 3) + (y >> 3)) & 1 else 180
    return bytes(buf)


def downsample_2x(rgba: bytes, w: int, h: int) -> tuple[bytes, int, int]:
    nw = max(1, w // 2)
    nh = max(1, h // 2)
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        sy = min(y * 2, h - 1)
        for x in range(nw):
            sx = min(x * 2, w - 1)
            si = (sy * w + sx) * 4
            di = (y * nw + x) * 4
            out[di:di + 4] = rgba[si:si + 4]
    return bytes(out), nw, nh


# ---------------------------------------------------------------------------
# .tex container builder (TEXV0005 / TEXI0001 / TEXB0003|0004 / TEXS0003)
# ---------------------------------------------------------------------------

def build_tex(
    format_id: int,
    flags: int,
    tex_w: int,
    tex_h: int,
    img_w: int,
    img_h: int,
    images_mipmaps: list[list[tuple[int, int, bytes, bool]]],
    container_magic: str = "TEXB0003",
    free_image_format: int = -1,
    is_video_mp4: int = 0,
    spritesheet: tuple[int, int, list[tuple[int, float, float, float, float, float, float, float]]] | None = None,
) -> bytes:
    out = bytearray()
    out.extend(b"TEXV0005\x00")
    out.extend(b"TEXI0001\x00")
    out.extend(struct.pack("<7I", format_id, flags, tex_w, tex_h, img_w, img_h, 0))
    out.extend(container_magic.encode("ascii") + b"\x00")
    out.extend(struct.pack("<I", len(images_mipmaps)))
    if container_magic in ("TEXB0003", "TEXB0004"):
        out.extend(struct.pack("<i", free_image_format))
    if container_magic == "TEXB0004":
        out.extend(struct.pack("<I", is_video_mp4))
    for mips in images_mipmaps:
        out.extend(struct.pack("<I", len(mips)))
        for mw, mh, raw_payload, use_lz4 in mips:
            if container_magic == "TEXB0004" and is_video_mp4 != 0 and free_image_format == -1:
                out.extend(struct.pack("<II", 0, 0))
                out.extend(b"{}\x00")
                out.extend(struct.pack("<I", 0))
            out.extend(struct.pack("<II", mw, mh))
            if container_magic in ("TEXB0002", "TEXB0003", "TEXB0004"):
                if use_lz4:
                    comp = lz4_compress_block(raw_payload)
                    out.extend(struct.pack("<III", 1, len(raw_payload), len(comp)))
                    out.extend(comp)
                else:
                    out.extend(struct.pack("<III", 0, 0, len(raw_payload)))
                    out.extend(raw_payload)
            else:
                out.extend(struct.pack("<I", len(raw_payload)))
                out.extend(raw_payload)
    if spritesheet is not None:
        gif_w, gif_h, frames = spritesheet
        out.extend(b"TEXS0003\x00")
        out.extend(struct.pack("<III", len(frames), gif_w, gif_h))
        for img_id, ft, fx, fy, fw, fwy, fhx, fh in frames:
            out.extend(struct.pack("<Ifffffff", img_id, ft, fx, fy, fw, fwy, fhx, fh))
    return bytes(out)


# ---------------------------------------------------------------------------
# .pkg archive builder (PKGV0002)
# ---------------------------------------------------------------------------

def build_pkg(magic: str, entries: list[tuple[str, bytes]]) -> bytes:
    mb = magic.encode("utf-8")
    out = bytearray()
    out.extend(struct.pack("<I", len(mb)))
    out.extend(mb)
    out.extend(struct.pack("<I", len(entries)))
    rel_off = 0
    payloads = []
    for path, data in entries:
        pb = path.encode("utf-8")
        out.extend(struct.pack("<I", len(pb)))
        out.extend(pb)
        out.extend(struct.pack("<II", rel_off, len(data)))
        rel_off += len(data)
        payloads.append(data)
    for data in payloads:
        out.extend(data)
    return bytes(out)


# ---------------------------------------------------------------------------
# .mdl puppet builder (MDLV0019 + MDLS0002 + MDAT0001 + MDLA0005)
# ---------------------------------------------------------------------------

def _mat4_identity() -> list[float]:
    return [
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    ]


def _mat4_translate(tx: float, ty: float, tz: float) -> list[float]:
    m = _mat4_identity()
    m[12] = tx
    m[13] = ty
    m[14] = tz
    return m


def build_sample_mdl() -> bytes:
    """Builds a valid MDLV0019 21-bone skinned puppet with 4096 vertices, channelmap submesh,
    MDLS0002 skeleton + default_local_poses, MDAT0001 attachments, and MDLA0005 animations
    with extra blend-channel tracks (matching frame-pkg's exact parser rules).
    """
    out = bytearray()
    # Flags: pos(1) | normal(2) | tangent4(4) | uv(8) | blend_idx(0x800000) | blend_w(0x1000000)
    primary_vflags = 0x0180_000F  # 80 bytes/vertex
    channel_vflags = 0x0080_0021  # 44 bytes/vertex (pos + blend_idx + uv4)

    out.extend(b"MDLV0019\x00")
    out.extend(struct.pack("<III", primary_vflags, 1, 2))  # 1 material per submesh, 2 submeshes

    # Submesh 0: 64x64 grid = 4096 vertices, 63*63*2 = 7938 triangles = 23814 indices
    mat0 = b"materials/models/puppet/body.json\x00"
    out.extend(mat0)
    out.extend(struct.pack("<I", 0))  # submesh_kind = 0 (standard)
    grid = 64
    half = 256.0
    out.extend(struct.pack("<6fI", -half, -half, 0.0, half, half, 0.0, primary_vflags))

    vbuf = bytearray()
    bone_count = 21
    for gy in range(grid):
        v = gy / (grid - 1)
        y = half - v * (half * 2.0)
        for gx in range(grid):
            u = gx / (grid - 1)
            x = -half + u * (half * 2.0)
            b0 = min(bone_count - 1, int(v * (bone_count - 1)))
            b1 = min(bone_count - 1, b0 + 1)
            w1 = (v * (bone_count - 1)) - b0
            w0 = 1.0 - w1
            # pos(3f), normal(3f), tangent(4f), blend_idx(4I), blend_w(4f), uv(2f) = 80 bytes
            vbuf.extend(struct.pack(
                "<3f3f4f4I4f2f",
                x, y, 0.0,
                0.0, 0.0, 1.0,
                1.0, 0.0, 0.0, 1.0,
                b0, b1, 0, 0,
                w0, w1, 0.0, 0.0,
                u, v,
            ))
    assert len(vbuf) == 4096 * 80
    out.extend(struct.pack("<I", len(vbuf)))
    out.extend(vbuf)

    ibuf = bytearray()
    for gy in range(grid - 1):
        for gx in range(grid - 1):
            i0 = gy * grid + gx
            i1 = i0 + 1
            i2 = i0 + grid
            i3 = i2 + 1
            ibuf.extend(struct.pack("<6H", i0, i2, i1, i1, i2, i3))
    out.extend(struct.pack("<I", len(ibuf)))
    out.extend(ibuf)

    # Submesh 1: channelmap overlay (submesh_kind = 2, blend_channel_count = 1)
    mat1 = b"materials/models/puppet/channelmap.json\x00"
    out.extend(mat1)
    out.extend(struct.pack("<II", 2, 1))  # submesh_kind = 2, blend_channel_count = 1
    out.extend(struct.pack("<6fI", -64.0, -64.0, 0.0, 64.0, 64.0, 0.0, channel_vflags))
    cbuf = bytearray()
    for (x, y, u, v) in [(-64.0, 64.0, 0.0, 0.0), (64.0, 64.0, 1.0, 0.0), (-64.0, -64.0, 0.0, 1.0), (64.0, -64.0, 1.0, 1.0)]:
        cbuf.extend(struct.pack("<3f4I4f", x, y, 0.0, 1, 0, 0, 0, u, v, u, v))
    out.extend(struct.pack("<I", len(cbuf)))
    out.extend(cbuf)
    cidx = struct.pack("<6H", 0, 2, 1, 1, 2, 3)
    out.extend(struct.pack("<I", len(cidx)))
    out.extend(cidx)

    # Section: MDLS0002 (21 bones + default_local_poses)
    mdls_start = len(out)
    out.extend(b"MDLS0002\x00")
    mdls_end_pos = len(out)
    out.extend(struct.pack("<II", 0, bone_count))  # placeholder section_end, bone_count
    bone_names = [
        "root", "spine_0", "spine_1", "chest", "neck", "head",
        "ear_l", "ear_r", "eye_l", "eye_r", "eyelid_l", "eyelid_r",
        "whisker_l", "whisker_r", "tail_0", "tail_1", "tail_2",
        "paw_l", "paw_r", "collar", "bell",
    ]
    parents = [-1, 0, 1, 2, 3, 4, 5, 5, 5, 5, 8, 9, 5, 5, 0, 14, 15, 1, 1, 4, 19]
    assert len(bone_names) == bone_count and len(parents) == bone_count
    for i in range(bone_count):
        out.extend(bone_names[i].encode("utf-8") + b"\x00")
        out.extend(struct.pack("<IiI", 1 if i == 0 else 0, parents[i], 64))
        tx = math.sin(i * 0.4) * 12.0
        ty = (i - 10) * 10.0
        out.extend(struct.pack("<16f", *_mat4_translate(tx, ty, 0.0)))
        out.extend(b'{"spring":false}\x00')
    # MDLS0002 tail: 2 flag bytes + has_default_pose=1 + bone_count * 64 bytes
    out.extend(struct.pack("<BBB", 0, 0, 1))
    for i in range(bone_count):
        tx = math.sin(i * 0.4) * 12.0
        ty = (i - 10) * 10.0 + (2.0 if i >= 6 else 0.0)
        out.extend(struct.pack("<16f", *_mat4_translate(tx, ty, 0.0)))
    mdls_end = len(out)
    struct.pack_into("<I", out, mdls_end_pos, mdls_end)

    # Section: MDAT0001 (3 attachments)
    out.extend(b"MDAT0001\x00")
    mdat_end_pos = len(out)
    out.extend(struct.pack("<IH", 0, 3))
    for bone_idx, aname, off_xy in [
        (5, "head_badge", (0.0, 24.0)),
        (16, "tail_sparkle", (14.0, -8.0)),
        (20, "collar_bell", (0.0, -6.0)),
    ]:
        out.extend(struct.pack("<H", bone_idx))
        out.extend(aname.encode("utf-8") + b"\x00")
        out.extend(struct.pack("<16f", *_mat4_translate(off_xy[0], off_xy[1], 0.0)))
    mdat_end = len(out)
    struct.pack_into("<I", out, mdat_end_pos, mdat_end)

    # Section: MDLA0005 (2 animation clips with extra blend-channel tracks)
    out.extend(b"MDLA0005\x00")
    mdla_end_pos = len(out)
    out.extend(struct.pack("<II", 0, 2))
    for clip_id, cname, mode, fps, frame_count in [
        (101, "idle_breathe", "loop", 30.0, 30),
        (102, "blink_nod", "mirror", 30.0, 20),
    ]:
        out.extend(struct.pack("<II", clip_id, 0))
        out.extend(cname.encode("utf-8") + b"\x00")
        out.extend(mode.encode("utf-8") + b"\x00")
        out.extend(struct.pack("<fIII", fps, frame_count, 0, bone_count))
        kf_count = frame_count + 1
        for b in range(bone_count):
            track_bytes = kf_count * 36
            out.extend(struct.pack("<II", 0, track_bytes))
            for f in range(kf_count):
                phase = (2.0 * math.pi * f) / max(frame_count, 1)
                px = math.sin(b * 0.4) * 12.0 + math.sin(phase + b * 0.2) * 1.5
                py = (b - 10) * 10.0 + math.cos(phase + b * 0.1) * 2.0
                rz = math.sin(phase + b * 0.3) * 0.06
                sx = 1.0 + math.sin(phase) * 0.02
                out.extend(struct.pack("<9f", px, py, 0.0, 0.0, 0.0, rz, sx, sx, 1.0))
        # 2 extra scalar blend-channel tracks (for puppettexturechannels)
        out.extend(struct.pack("<I", 2))
        for ch in range(2):
            out.extend(struct.pack("<II", 0, kf_count * 4))
            for f in range(kf_count):
                phase = (2.0 * math.pi * f) / max(frame_count, 1)
                w = 0.5 + 0.5 * math.sin(phase + ch * math.pi)
                out.extend(struct.pack("<f", w))
        # MDLA0005 fixed 30-byte clip trailer
        out.extend(bytes(30))
    mdla_end = len(out)
    struct.pack_into("<I", out, mdla_end_pos, mdla_end)

    # Trailing 0x00 sentinel
    out.append(0x00)
    return bytes(out)


# ---------------------------------------------------------------------------
# Live2D Cubism 4.2 clean-room .moc3 binary fixture (per public moc3.hexpat)
# ---------------------------------------------------------------------------

def build_cleanroom_moc3() -> bytes:
    """Constructs a minimal, internally consistent Cubism 4.2 (version=4, LE) .moc3 file
    following the public SectionOffsetTable layout (0x40..0x2c0) and RuntimeAddressMap (0x2c0..0x740).
    """
    n_parts = 2
    n_deformers = 2  # 1 warp + 1 rotation
    n_warp = 1
    n_rot = 1
    n_meshes = 4
    n_params = 6
    n_part_kf = n_parts
    n_warp_kf = n_warp
    n_rot_kf = n_rot
    n_mesh_kf = n_meshes
    n_verts_total = n_meshes * 4
    n_indices_total = n_meshes * 6
    n_keyform_pos = n_warp * 4 * 2 + n_verts_total * 2  # XY pairs as float count
    n_pbind_idx = 0
    n_kf_bind = 0
    n_pbind = 0
    n_keys = 0
    n_masks = 0
    n_dog = 1
    n_dog_obj = n_meshes
    n_glue = 0
    n_glue_info = 0
    n_glue_kf = 0

    buf = bytearray(0x740)  # Header(0x40) + SectionOffsetTable(0x280) + RuntimeAddressMap(0x480)
    # Header @ 0x00
    buf[0:4] = b"MOC3"
    buf[4] = 4  # Version::V4_02_00
    buf[5] = 0  # Little endian

    def align64() -> None:
        rem = len(buf) % 64
        if rem:
            buf.extend(bytes(64 - rem))

    def append_sec(raw: bytes) -> int:
        align64()
        off = len(buf)
        buf.extend(raw if raw else bytes(4))
        return off

    def pack_ids(names: list[str]) -> bytes:
        b = bytearray()
        for s in names:
            enc = s.encode("utf-8")[:63]
            b.extend(enc + bytes(64 - len(enc)))
        return bytes(b)

    # CountInfoTable (128 bytes reserved + 23 u32s base + 9 u32s V4.2)
    count_info = bytearray(128)
    count_info.extend(struct.pack(
        "<23I",
        n_parts, n_deformers, n_warp, n_rot, n_meshes, n_params,
        n_part_kf, n_warp_kf, n_rot_kf, n_mesh_kf,
        n_keyform_pos, n_pbind_idx, n_kf_bind, n_pbind, n_keys,
        n_verts_total * 2,  # uvs count (float count)
        n_indices_total, n_masks, n_dog, n_dog_obj,
        n_glue, n_glue_info, n_glue_kf,
    ))
    # V4.2 color & blend shape counts (all 0)
    count_info.extend(struct.pack("<9I", 0, 0, 0, 0, 0, 0, 0, 0, 0))
    off_count_info = append_sec(bytes(count_info))

    # CanvasInfo (pixelsPerUnit, originX, originY, width, height, flags + 43 pad = 64 bytes)
    canvas = bytearray(struct.pack("<5fB", 100.0, 512.0, 512.0, 1024.0, 1024.0, 0))
    canvas.extend(bytes(43))
    off_canvas = append_sec(bytes(canvas))

    # Collect section offsets in exact moc3.hexpat SectionOffsetTable<V4_02_00> order
    offsets: list[int] = [off_count_info, off_canvas]

    # PartOffsets
    offsets.extend([
        append_sec(bytes(n_parts * 8)),
        append_sec(pack_ids(["PartBody", "PartHead"])),
        append_sec(struct.pack(f"<{n_parts}i", -1, -1)),
        append_sec(struct.pack(f"<{n_parts}i", 0, 1)),
        append_sec(struct.pack(f"<{n_parts}i", 1, 1)),
        append_sec(struct.pack(f"<{n_parts}I", 1, 1)),
        append_sec(struct.pack(f"<{n_parts}I", 1, 1)),
        append_sec(struct.pack(f"<{n_parts}i", -1, 0)),
    ])

    # DeformerOffsets
    offsets.extend([
        append_sec(bytes(n_deformers * 8)),
        append_sec(pack_ids(["WarpBody", "RotHead"])),
        append_sec(struct.pack(f"<{n_deformers}i", -1, -1)),
        append_sec(struct.pack(f"<{n_deformers}I", 1, 1)),
        append_sec(struct.pack(f"<{n_deformers}I", 1, 1)),
        append_sec(struct.pack(f"<{n_deformers}i", 0, 1)),
        append_sec(struct.pack(f"<{n_deformers}i", -1, 0)),
        append_sec(struct.pack(f"<{n_deformers}I", 0, 1)),  # 0=WARP, 1=ROTATION
        append_sec(struct.pack(f"<{n_deformers}i", 0, 0)),
    ])

    # WarpDeformerOffsets
    offsets.extend([
        append_sec(struct.pack(f"<{n_warp}i", -1)),
        append_sec(struct.pack(f"<{n_warp}i", 0)),
        append_sec(struct.pack(f"<{n_warp}i", 1)),
        append_sec(struct.pack(f"<{n_warp}i", 4)),
        append_sec(struct.pack(f"<{n_warp}I", 1)),
        append_sec(struct.pack(f"<{n_warp}I", 1)),
    ])

    # RotationDeformerOffsets
    offsets.extend([
        append_sec(struct.pack(f"<{n_rot}i", -1)),
        append_sec(struct.pack(f"<{n_rot}i", 0)),
        append_sec(struct.pack(f"<{n_rot}i", 1)),
        append_sec(struct.pack(f"<{n_rot}f", 0.0)),
    ])

    # ArtMeshOffsets (4 quads: bg, body, face, eyes)
    offsets.extend([
        append_sec(bytes(n_meshes * 8)),
        append_sec(bytes(n_meshes * 8)),
        append_sec(bytes(n_meshes * 8)),
        append_sec(bytes(n_meshes * 8)),
        append_sec(pack_ids(["ArtMeshBG", "ArtMeshBody", "ArtMeshFace", "ArtMeshEyes"])),
        append_sec(struct.pack(f"<{n_meshes}i", -1, -1, -1, -1)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 1, 2, 3)),
        append_sec(struct.pack(f"<{n_meshes}i", 1, 1, 1, 1)),
        append_sec(struct.pack(f"<{n_meshes}I", 1, 1, 1, 1)),
        append_sec(struct.pack(f"<{n_meshes}I", 1, 1, 1, 1)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 0, 1, 1)),
        append_sec(struct.pack(f"<{n_meshes}i", -1, 0, 1, 1)),
        append_sec(struct.pack(f"<{n_meshes}I", 0, 0, 0, 0)),  # textureNos
        append_sec(bytes([0, 0, 1, 0])),  # DrawableFlags: blendMode=0/1, doubleSided=0
        append_sec(struct.pack(f"<{n_meshes}i", 4, 4, 4, 4)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 8, 16, 24)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 6, 12, 18)),
        append_sec(struct.pack(f"<{n_meshes}i", 6, 6, 6, 6)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_meshes}i", 0, 0, 0, 0)),
    ])

    # ParameterOffsets
    param_ids = ["ParamAngleX", "ParamAngleY", "ParamAngleZ", "ParamEyeLOpen", "ParamEyeROpen", "ParamBreath"]
    offsets.extend([
        append_sec(bytes(n_params * 8)),
        append_sec(pack_ids(param_ids)),
        append_sec(struct.pack(f"<{n_params}f", 30.0, 30.0, 30.0, 1.0, 1.0, 1.0)),
        append_sec(struct.pack(f"<{n_params}f", -30.0, -30.0, -30.0, 0.0, 0.0, 0.0)),
        append_sec(struct.pack(f"<{n_params}f", 0.0, 0.0, 0.0, 1.0, 1.0, 0.0)),
        append_sec(struct.pack(f"<{n_params}I", 0, 0, 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_params}I", 2, 2, 2, 2, 2, 2)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
    ])

    # PartKeyformOffsets
    offsets.append(append_sec(struct.pack(f"<{n_part_kf}f", 100.0, 500.0)))

    # WarpDeformerKeyformOffsets
    offsets.extend([
        append_sec(struct.pack(f"<{n_warp_kf}f", 1.0)),
        append_sec(struct.pack(f"<{n_warp_kf}i", 0)),
    ])

    # RotationDeformerKeyformOffsets
    offsets.extend([
        append_sec(struct.pack(f"<{n_rot_kf}f", 1.0)),
        append_sec(struct.pack(f"<{n_rot_kf}f", 0.0)),
        append_sec(struct.pack(f"<{n_rot_kf}f", 0.0)),
        append_sec(struct.pack(f"<{n_rot_kf}f", 1.2)),
        append_sec(struct.pack(f"<{n_rot_kf}f", 1.0)),
        append_sec(struct.pack(f"<{n_rot_kf}I", 0)),
        append_sec(struct.pack(f"<{n_rot_kf}I", 0)),
    ])

    # ArtMeshKeyformOffsets
    offsets.extend([
        append_sec(struct.pack(f"<{n_mesh_kf}f", 1.0, 1.0, 1.0, 1.0)),
        append_sec(struct.pack(f"<{n_mesh_kf}f", 100.0, 300.0, 500.0, 700.0)),
        append_sec(struct.pack(f"<{n_mesh_kf}i", 8, 16, 24, 32)),
    ])

    # KeyformPositionOffsets (4 warp verts + 16 mesh verts = 20 XY pairs)
    kpos = [-1.0, -1.0, 1.0, -1.0, -1.0, 1.0, 1.0, 1.0]  # warp
    for m_idx in range(n_meshes):
        s = 0.5 + m_idx * 0.1
        y0 = -s + m_idx * 0.05
        kpos.extend([-s, y0, s, y0, -s, y0 + s * 2.0, s, y0 + s * 2.0])
    offsets.append(append_sec(struct.pack(f"<{len(kpos)}f", *kpos)))

    # ParameterBindingIndices, KeyformBindings, ParameterBindings, Keys (empty)
    offsets.extend([
        append_sec(b""),  # ParameterBindingIndices
        append_sec(b""), append_sec(b""),  # KeyformBindings (2)
        append_sec(b""), append_sec(b""),  # ParameterBindings (2)
        append_sec(b""),  # Keys
    ])

    # UVs (16 pairs)
    uvs = [0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0] * n_meshes
    offsets.append(append_sec(struct.pack(f"<{len(uvs)}f", *uvs)))

    # PositionIndices (4 * 6 s16)
    pidx = []
    for _ in range(n_meshes):
        pidx.extend([0, 1, 2, 1, 3, 2])
    offsets.append(append_sec(struct.pack(f"<{len(pidx)}h", *pidx)))

    # DrawableMasks (empty)
    offsets.append(append_sec(b""))

    # DrawOrderGroups (1 group covering all 4 artmeshes)
    offsets.extend([
        append_sec(struct.pack("<i", 0)),
        append_sec(struct.pack("<i", n_dog_obj)),
        append_sec(struct.pack("<i", n_dog_obj)),
        append_sec(struct.pack("<I", 1000)),
        append_sec(struct.pack("<I", 0)),
    ])

    # DrawOrderGroupObjects
    offsets.extend([
        append_sec(struct.pack(f"<{n_dog_obj}I", 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_dog_obj}i", 0, 1, 2, 3)),
        append_sec(struct.pack(f"<{n_dog_obj}i", 0, 1, 2, 3)),
    ])

    # Glue, GlueInfo, GlueKeyforms (empty: 9 + 2 + 1 = 12 offsets)
    for _ in range(12):
        offsets.append(append_sec(b""))

    # V3.03 WarpDeformerKeyformOffsetsV3_3
    offsets.append(append_sec(struct.pack(f"<{n_warp}I", 0)))

    # V4.02 sections:
    # ParameterExtensions (3)
    offsets.extend([
        append_sec(bytes(n_params * 8)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
    ])
    # WarpDeformerKeyformOffsetsV4_2 (1)
    offsets.append(append_sec(struct.pack(f"<{n_warp}i", -1)))
    # RotationDeformerOffsetsV4_2 (1)
    offsets.append(append_sec(struct.pack(f"<{n_rot}i", -1)))
    # ArtMeshOffsetsV4_2 (1)
    offsets.append(append_sec(struct.pack(f"<{n_meshes}i", -1, -1, -1, -1)))
    # KeyformMultiplyColors (3), KeyformScreenColors (3)
    for _ in range(6):
        offsets.append(append_sec(b""))
    # ParameterOffsetsV4_2 (3)
    offsets.extend([
        append_sec(struct.pack(f"<{n_params}I", 0, 0, 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
        append_sec(struct.pack(f"<{n_params}i", 0, 0, 0, 0, 0, 0)),
    ])
    # BlendShapeParameterBindings(3), BlendShapeKeyformBindings(5),
    # BlendShapesWarp(3), BlendShapesArtMesh(3), ConstraintIndices(1),
    # Constraints(3), ConstraintValues(2) => 20 empty offsets
    for _ in range(20):
        offsets.append(append_sec(b""))

    assert 0x40 + len(offsets) * 4 <= 0x2C0, f"Offset table overflow: {len(offsets)} entries"
    struct.pack_into(f"<{len(offsets)}I", buf, 0x40, *offsets)
    align64()
    return bytes(buf)


# ---------------------------------------------------------------------------
# Shader corpus (27 GLSL shaders + manifest.json)
# ---------------------------------------------------------------------------

def build_shader_corpus() -> tuple[dict[str, str], dict]:
    shaders: dict[str, str] = {}
    manifest_entries = []

    shaders["common/lighting.h"] = """// Shared clean-room lighting helpers
uniform vec3 g_LightColor[4];
uniform vec4 g_LightPosition[4];
vec3 calcPointLight(vec3 worldPos, vec3 normal, vec3 lightPos, vec3 color, float radius) {
    vec3 delta = lightPos - worldPos;
    float d = length(delta);
    float att = clamp(1.0 - d / max(radius, 0.001), 0.0, 1.0);
    return color * (att * att) * max(dot(normal, normalize(delta)), 0.0);
}
"""
    shaders["common/blending.h"] = """// Shared clean-room blend helpers
vec3 blendScreen(vec3 base, vec3 top) { return 1.0 - (1.0 - base) * (1.0 - top); }
vec3 blendMultiply(vec3 base, vec3 top) { return base * top; }
vec3 blendOverlay(vec3 base, vec3 top) {
    return mix(2.0 * base * top, 1.0 - 2.0 * (1.0 - base) * (1.0 - top), step(0.5, base));
}
"""
    specs = [
        ("genericimage4", ["TRANSFORM", "LIGHTING", "MASK"], "image"),
        ("generic4", ["SKINNING", "BONECOUNT", "NORMALMAP", "SHADOWS"], "mesh3d"),
        ("puppettexturechannels", ["SKINNING", "CHANNELMAP", "BLENDMODE"], "puppet"),
        ("waterwaves", ["DIRECTION", "MASK"], "effect"),
        ("godrays", ["SAMPLES", "NOISE"], "effect"),
        ("blur_precise_gaussian", ["VERTICAL", "KERNEL"], "post"),
        ("bloom_downsample", ["THRESHOLD"], "post"),
        ("bloom_combine", ["HDR"], "post"),
        ("ssao_halfres", ["RADIUS", "SAMPLES"], "post"),
        ("shadow_depth", ["SKINNING"], "shadow"),
        ("foliagesway", ["PHASE", "WIND"], "effect"),
        ("clouds", ["LAYER", "SPEED"], "effect"),
        ("shake", ["AMPLITUDE", "NOISE"], "effect"),
        ("filmgrain", ["COLORED"], "effect"),
        ("chromaticaberration", ["RADIAL"], "effect"),
        ("vignette", ["SOFTNESS"], "effect"),
        ("colorgrading", ["LUT", "TONEMAP"], "post"),
        ("ripple", ["CENTERED"], "effect"),
        ("scroll", ["WRAP"], "effect"),
        ("tint", ["BLENDMODE"], "effect"),
        ("opacity", ["MASK"], "effect"),
        ("pulse", ["AUDIO"], "effect"),
        ("fire", ["DISTORT"], "effect"),
        ("smoke", ["SOFT"], "effect"),
        ("rain", ["STREAKS"], "effect"),
        ("sparkles", ["TWINKLE"], "effect"),
        ("particle_sprite", ["TRAIL", "ADDITIVE"], "particle"),
    ]
    assert len(specs) == 27
    for idx, (name, combos, category) in enumerate(specs):
        combo_decls = "\n".join(f"// [COMBO] {{\"material\":\"ui_{c.lower()}\",\"combo\":\"{c}\",\"default\":{idx % 2}}}" for c in combos)
        inc_hdr = '#include "common/lighting.h"\n#include "common/blending.h"\n' if idx % 2 == 0 else '#include "common/blending.h"\n'
        skin_block = """
#if SKINNING
uniform mat4x3 g_Bones[21];
attribute vec4 a_BlendIndices;
attribute vec4 a_BlendWeights;
#endif
""" if "SKINNING" in combos else ""
        channel_block = """
#if CHANNELMAP
uniform sampler2D g_Texture1; // blend channelmap
uniform vec4 g_ChannelWeights;
#endif
""" if "CHANNELMAP" in combos else ""
        vert = f"""{combo_decls}
{inc_hdr}{skin_block}
uniform mat4 g_ModelViewProjectionMatrix;
uniform float g_Time;
attribute vec3 a_Position;
attribute vec2 a_TexCoord;
varying vec2 v_TexCoord;
void main() {{
    vec3 pos = a_Position;
    pos.x += sin(g_Time + pos.y * 0.02) * {0.1 * (idx + 1):.2f};
    gl_Position = g_ModelViewProjectionMatrix * vec4(pos, 1.0);
    v_TexCoord = a_TexCoord;
}}
"""
        frag = f"""{combo_decls}
{inc_hdr}{channel_block}
uniform sampler2D g_Texture0;
uniform float g_Time;
uniform float g_AudioSpectrum64Left[64];
varying vec2 v_TexCoord;
void main() {{
    vec2 uv = v_TexCoord + vec2(sin(g_Time * 0.5 + v_TexCoord.y * 6.28318) * 0.005, 0.0);
    vec4 tex = texture2D(g_Texture0, uv);
    float audio = g_AudioSpectrum64Left[0];
    vec3 col = tex.rgb * (0.85 + 0.15 * audio);
    gl_FragColor = vec4(col, tex.a);
}}
"""
        shaders[f"{name}.vert"] = vert
        shaders[f"{name}.frag"] = frag
        manifest_entries.append({
            "index": idx,
            "name": name,
            "category": category,
            "vert": f"{name}.vert",
            "frag": f"{name}.frag",
            "combos": combos,
        })
    return shaders, {"count": len(manifest_entries), "shaders": manifest_entries}


# ---------------------------------------------------------------------------
# Complex JSONC scene.json (32 layers, 27 effects, 11 particles, 4 lights, SSAO, scripts)
# ---------------------------------------------------------------------------

def build_scene_jsonc(rng: random.Random) -> tuple[str, dict]:
    objects = []
    oid = 1
    # Background + 12 image layers carrying 27 effects total
    effect_names = [
        "waterwaves", "godrays", "foliagesway", "clouds", "shake",
        "filmgrain", "chromaticaberration", "vignette", "colorgrading", "ripple",
        "scroll", "tint", "opacity", "pulse", "fire",
        "smoke", "rain", "sparkles", "blur", "bloom",
        "sharpen", "edgeglow", "heatwave", "glitch", "caustics",
        "twirl", "perspective",
    ]
    assert len(effect_names) == 27
    eff_cursor = 0
    for i in range(13):
        n_eff = 3 if i < 1 else 2  # 3 + 12*2 = 27
        effects = []
        for _ in range(n_eff):
            en = effect_names[eff_cursor]
            eff_cursor += 1
            effects.append({
                "id": 1000 + eff_cursor,
                "name": en,
                "file": f"effects/{en}/effect.json",
                "visible": True,
                "passes": [{
                    "combos": {"BLENDMODE": eff_cursor % 3},
                    "constantshadervalues": {"strength": round(0.15 + (eff_cursor % 5) * 0.1, 2)},
                }],
            })
        obj = {
            "id": oid,
            "name": f"layer_image_{i:02d}",
            "image": f"models/layer_{i:02d}.json",
            "origin": f"{960 + (i - 6) * 40:.1f} {540 + ((i % 3) - 1) * 30:.1f} {i * -2.0:.1f}",
            "scale": "1.0 1.0 1.0",
            "angles": "0.0 0.0 0.0",
            "size": "1920.0 1080.0",
            "alpha": {
                "value": 0.95,
                "script": "export function update(value) { return 0.8 + 0.2 * Math.sin(engine.runtime); }" if i % 4 == 0 else None,
            } if i % 4 == 0 else 1.0,
            "visible": True,
            "color": "1.0 1.0 1.0",
            "colorBlendMode": i % 4,
            "parallaxDepth": f"{i * 0.05:.2f} {i * 0.03:.2f}",
            "effects": effects,
        }
        if i == 1:
            obj["animationlayers"] = [{"animation": 101, "rate": 1.0, "blend": 1.0, "visible": True, "additive": False}]
        objects.append(obj)
        oid += 1
    assert eff_cursor == 27

    # 11 particle systems
    for i in range(11):
        objects.append({
            "id": oid,
            "name": f"particles_{i:02d}",
            "particle": f"particles/sys_{i:02d}.json",
            "origin": f"{rng.randint(100, 1820)}.0 {rng.randint(80, 1000)}.0 {10.0 + i:.1f}",
            "scale": "1.0 1.0 1.0",
            "angles": "0.0 0.0 0.0",
            "visible": True,
            "instanceoverride": {"rate": round(0.5 + i * 0.15, 2), "speed": 1.0, "count": 1.0},
        })
        oid += 1

    # 4 shadow-casting lights
    for i in range(4):
        objects.append({
            "id": oid,
            "name": f"light_{i}",
            "light": "point" if i % 2 == 0 else "spot",
            "origin": f"{300 + i * 420}.0 {200 + (i % 2) * 350}.0 250.0",
            "color": f"{0.8 + 0.05 * i:.2f} {0.75 + 0.04 * i:.2f} {0.95 - 0.08 * i:.2f}",
            "radius": 650.0,
            "intensity": 1.2 + 0.15 * i,
            "castshadow": True,
            "visible": True,
        })
        oid += 1

    # 2 text layers (clock + media info) + 2 sound layers = 32 layers total!
    objects.append({
        "id": oid,
        "name": "clock_text",
        "text": {
            "value": "12:00",
            "script": "export function update(value) { return new Intl.DateTimeFormat('en-US', {hour:'2-digit',minute:'2-digit'}).format(new Date()); }",
        },
        "font": "systemfont_sans",
        "pointsize": 48,
        "origin": "960.0 820.0 20.0",
        "visible": True,
    })
    oid += 1
    objects.append({
        "id": oid,
        "name": "now_playing_text",
        "text": {
            "value": "Track",
            "script": "export function update(value) { return engine.mediaTitle || value; }",
        },
        "font": "systemfont_sans",
        "pointsize": 24,
        "origin": "960.0 880.0 20.0",
        "visible": True,
    })
    oid += 1
    for i in range(2):
        objects.append({
            "id": oid,
            "name": f"ambient_sound_{i}",
            "sound": [f"sounds/loop_{i}.wav"],
            "playbackmode": "loop",
            "volume": 0.45,
            "mintime": 0.0,
            "maxtime": 5.0,
            "startsilent": False,
            "visible": True,
        })
        oid += 1

    assert len(objects) == 32

    scene_obj = {
        "version": 1,
        "camera": {"center": "0 0 -1", "eye": "0 0 0", "up": "0 1 0"},
        "general": {
            "ambientcolor": "0.3 0.32 0.38",
            "skylightcolor": "0.5 0.55 0.65",
            "clearcolor": "0.04 0.05 0.08",
            "clearenabled": True,
            "bloom": True,
            "bloomstrength": 1.6,
            "bloomthreshold": 0.65,
            "bloomhdrfeather": 0.1,
            "bloomhdriterations": 8,
            "bloomhdrscatter": 1.6,
            "bloomhdrstrength": 1.8,
            "bloomhdrthreshold": 1.0,
            "camerafade": True,
            "cameraparallax": True,
            "cameraparallaxamount": 0.4,
            "cameraparallaxdelay": 0.1,
            "cameraparallaxmouseinfluence": 0.5,
            "camerashake": True,
            "camerashakeamplitude": 0.25,
            "camerashakeroughness": 0.3,
            "camerashakespeed": 0.8,
            "fov": 50.0,
            "nearz": 0.01,
            "farz": 10000.0,
            "orthogonalprojection": {"width": 1920, "height": 1080},
            "zoom": 1.0,
            "ssao": {"enabled": True, "resolution": "half", "radius": 0.5, "intensity": 0.8},
            "note_url": "https://example.com/*not_a_comment*, }",
        },
        "objects": objects,
    }
    raw_json = json.dumps(scene_obj, indent=2)
    # Inject BOM, line comments, block comments, and trailing commas matching WE jsoncpp quirks
    jsonc = (
        "\ufeff// Generated clean-room Wallpaper Engine JSONC benchmark scene\n"
        "/* 32 layers, 27 effects, 11 particles, 4 shadow lights, SSAO */\n"
        + raw_json[:-2]
        + ",\n}\n"
    )
    jsonc = jsonc.replace('  "version": 1,', '  // Schema header\n  "version": 1,')
    jsonc = jsonc.replace('"visible": true\n', '"visible": true,\n')

    project_obj = {
        "contentrating": "Everyone",
        "description": "Clean-room multi-layer scene fixture for frame-blood benchmarks.",
        "file": "scene.json",
        "general": {
            "properties": {
                "schemecolor": {"order": 0, "text": "Scheme Color", "type": "color", "value": "0.18 0.24 0.36"},
                "audio_reactive": {"order": 1, "text": "Audio Reactive", "type": "bool", "value": True},
                "parallax_strength": {"order": 2, "text": "Parallax", "type": "slider", "min": 0.0, "max": 1.0, "value": 0.5},
                "clock_format": {
                    "order": 3, "text": "Clock Format", "type": "combo", "value": 1,
                    "options": [{"label": "24h", "value": 0}, {"label": "12h", "value": 1}],
                },
            }
        },
        "preview": "preview.jpg",
        "tags": ["Landscape", "Relaxing", "Audio Responsive"],
        "title": "Frame-Blood Synthetic Morning Forest",
        "type": "scene",
        "version": 1,
    }
    return jsonc, project_obj


# ---------------------------------------------------------------------------
# SceneScript corpus
# ---------------------------------------------------------------------------

def build_scripts_corpus() -> dict[str, str]:
    return {
        "clock_intl.js": """'use strict';
export function update(value) {
    const now = new Date(1766500000000 + Math.floor(engine.runtime * 1000));
    const fmt = new Intl.DateTimeFormat('en-US', {
        weekday: 'short', month: 'short', day: '2-digit', hour: '2-digit', minute: '2-digit', second: '2-digit'
    });
    return fmt.format(now);
}
""",
        "audio_bars.js": """'use strict';
const bars = engine.registerAudioBuffers(64);
export function update(value) {
    let sum = 0.0;
    for (let i = 0; i < 64; i++) {
        const s = (bars.average[i] || 0.0) * (1.0 + i * 0.03);
        sum += Math.min(1.0, s);
    }
    return sum / 64.0;
}
""",
        "spring_physics.js": """'use strict';
let pos = 0.0;
let vel = 0.0;
export function update(value) {
    const target = engine.cursorScreenPosition.x - 0.5;
    const dt = Math.min(engine.frametime || 0.033, 0.05);
    const k = 120.0;
    const damp = 14.0;
    vel += ((target - pos) * k - vel * damp) * dt;
    pos += vel * dt;
    return value + pos * 40.0;
}
""",
        "color_oscillation.js": """'use strict';
export function update(value) {
    const t = engine.runtime;
    const r = 0.5 + 0.5 * Math.sin(t * 1.1);
    const g = 0.5 + 0.5 * Math.sin(t * 1.3 + 2.094);
    const b = 0.5 + 0.5 * Math.sin(t * 1.7 + 4.188);
    return new Vec3(r, g, b);
}
""",
        "transform_oscillation.js": """'use strict';
export function update(value) {
    const t = engine.runtime;
    return new Vec3(
        960.0 + Math.sin(t * 0.8) * 18.0,
        540.0 + Math.cos(t * 0.6) * 10.0,
        Math.sin(t * 0.4) * 5.0
    );
}
""",
    }


# ---------------------------------------------------------------------------
# 48 kHz stereo PCM f32 audio (10 s = 480,000 stereo frames = 960,000 samples)
# ---------------------------------------------------------------------------

def build_audio_pcm() -> tuple[bytes, dict]:
    sample_rate = 48_000
    seconds = 10
    frames = sample_rate * seconds
    left_freqs = [60.0, 440.0, 2000.0]
    right_freqs = [110.0, 880.0, 4000.0]
    two_pi = 2.0 * math.pi
    buf = bytearray(frames * 8)
    # Use a repeating 1-second buffer (48,000 frames) because all frequencies are exact integers (1 Hz periodic!)
    one_sec = bytearray(sample_rate * 8)
    for i in range(sample_rate):
        t = i / sample_rate
        lv = 0.4 * math.sin(two_pi * 60.0 * t) + 0.35 * math.sin(two_pi * 440.0 * t) + 0.25 * math.sin(two_pi * 2000.0 * t)
        rv = 0.4 * math.sin(two_pi * 110.0 * t) + 0.35 * math.sin(two_pi * 880.0 * t) + 0.25 * math.sin(two_pi * 4000.0 * t)
        struct.pack_into("<ff", one_sec, i * 8, lv, rv)
    for s in range(seconds):
        off = s * len(one_sec)
        buf[off:off + len(one_sec)] = one_sec
    meta = {
        "format": "f32le_interleaved_stereo",
        "sample_rate": sample_rate,
        "channels": 2,
        "duration_sec": seconds,
        "frames": frames,
        "samples": frames * 2,
        "fft_size": 2048,
        "bands_per_channel": 64,
        "left_peaks_hz": left_freqs,
        "right_peaks_hz": right_freqs,
    }
    return bytes(buf), meta


# ---------------------------------------------------------------------------
# 500-item UI library index
# ---------------------------------------------------------------------------

def build_ui_library(rng: random.Random) -> dict:
    wtypes = ["scene", "video", "web", "live2d", "application", "music"]
    sources = ["Workshop", "WE Preset", "My Project", "Custom"]
    tags_pool = ["Anime", "Landscape", "Abstract", "Cyberpunk", "Nature", "Pixel Art", "Audio Responsive", "Minimal", "Sci-Fi", "Relaxing"]
    items = []
    for i in range(500):
        wt = wtypes[i % len(wtypes)]
        src = sources[i % len(sources)]
        t0 = tags_pool[i % len(tags_pool)]
        t1 = tags_pool[(i * 3 + 2) % len(tags_pool)]
        w = 3840 if i % 5 == 0 else (2560 if i % 3 == 0 else 1920)
        h = 2160 if w == 3840 else (1440 if w == 2560 else 1080)
        items.append({
            "id": str(3_000_000_000 + i),
            "title": f"Wallpaper {i:03d} — {t0} {wt.title()}",
            "type": wt,
            "source": src,
            "tags": [t0, t1] if t0 != t1 else [t0],
            "favorite": (i % 17 == 0),
            "size_bytes": rng.randint(250_000, 120_000_000),
            "width": w,
            "height": h,
            "thumb_key": f"thumb_{3_000_000_000 + i}.jpg",
            "thumb_w": 320,
            "thumb_h": 180,
            "updated_unix": 1760000000 + i * 3600,
        })
    return {"count": len(items), "items": items}


# ---------------------------------------------------------------------------
# Main generator
# ---------------------------------------------------------------------------

def write_file(path: Path, data: bytes | str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, str):
        path.write_text(data, encoding="utf-8")
    else:
        path.write_bytes(data)


def main() -> None:
    rng = random.Random(SEED)
    print(f"Generating deterministic fixtures into {DATA} ...")

    # 1. Textures (tex/)
    tex_dir = DATA / "tex"
    rgba256 = make_pattern_rgba(256, 256, phase=1)
    rgba256_m1, m1w, m1h = downsample_2x(rgba256, 256, 256)
    rgba256_m2, m2w, m2h = downsample_2x(rgba256_m1, m1w, m1h)

    rgba1024 = make_gradient_rgba(1024, 1024, seed=2)
    rgba2048 = make_gradient_rgba(2048, 2048, seed=5)

    # Uncompressed RGBA8888 (256x256 + mip chain + 1024x1024)
    tex_rgba_raw = build_tex(0, 0, 256, 256, 256, 256, [[(256, 256, rgba256, False), (m1w, m1h, rgba256_m1, False), (m2w, m2h, rgba256_m2, False)]])
    tex_rgba_1024 = build_tex(0, 0, 1024, 1024, 1024, 1024, [[(1024, 1024, rgba1024, False)]])
    write_file(tex_dir / "rgba8888_256.tex", tex_rgba_raw)
    write_file(tex_dir / "rgba8888_1024.tex", tex_rgba_1024)

    # RG88 (256x256)
    rg88 = bytearray(256 * 256 * 2)
    for i in range(256 * 256):
        rg88[i * 2] = rgba256[i * 4]
        rg88[i * 2 + 1] = rgba256[i * 4 + 1]
    tex_rg88 = build_tex(8, 0, 256, 256, 256, 256, [[(256, 256, bytes(rg88), False)]])
    write_file(tex_dir / "rg88_256.tex", tex_rg88)

    # DXT1 / DXT3 / DXT5 (256x256 with mipmaps, raw + LZ4 TEXB0003/TEXB0004)
    dxt1_m0 = encode_dxt1(rgba256, 256, 256)
    dxt1_m1 = encode_dxt1(rgba256_m1, m1w, m1h)
    dxt3_m0 = encode_dxt3(rgba256, 256, 256)
    dxt5_m0 = encode_dxt5(rgba256, 256, 256)
    dxt5_m1 = encode_dxt5(rgba256_m1, m1w, m1h)

    tex_dxt1 = build_tex(7, 0, 256, 256, 256, 256, [[(256, 256, dxt1_m0, False), (m1w, m1h, dxt1_m1, False)]])
    tex_dxt3 = build_tex(6, 0, 256, 256, 256, 256, [[(256, 256, dxt3_m0, False)]])
    tex_dxt5_lz4_v3 = build_tex(4, 0, 256, 256, 256, 256, [[(256, 256, dxt5_m0, True), (m1w, m1h, dxt5_m1, True)]], container_magic="TEXB0003")
    tex_dxt5_lz4_v4 = build_tex(4, 0, 256, 256, 256, 256, [[(256, 256, dxt5_m0, True), (m1w, m1h, dxt5_m1, True)]], container_magic="TEXB0004", is_video_mp4=0)
    # 2048x2048 LZ4 TEXB0003 RGBA8888 (fast gradient compresses well while testing 16 MB raw unpack!)
    tex_rgba_2048_lz4 = build_tex(0, 0x02, 2048, 2048, 2048, 2048, [[(2048, 2048, rgba2048, True)]], container_magic="TEXB0003")

    write_file(tex_dir / "dxt1_256.tex", tex_dxt1)
    write_file(tex_dir / "dxt3_256.tex", tex_dxt3)
    write_file(tex_dir / "dxt5_lz4_texb3_256.tex", tex_dxt5_lz4_v3)
    write_file(tex_dir / "dxt5_lz4_texb4_256.tex", tex_dxt5_lz4_v4)
    write_file(tex_dir / "rgba8888_lz4_2048.tex", tex_rgba_2048_lz4)

    # 16-frame TEXS0003 spritesheets (1024x1024 and 2048x2048 atlases, 4x4 grid)
    for atlas_sz in (1024, 2048):
        cell = atlas_sz // 4
        atlas_src = make_gradient_rgba(atlas_sz, atlas_sz, seed=9 if atlas_sz == 1024 else 13)
        frames = []
        for idx in range(16):
            gx = idx % 4
            gy = idx // 4
            frames.append((0, 0.0625, float(gx * cell), float(gy * cell), float(cell), 0.0, 0.0, float(cell)))
        tex_sprite = build_tex(
            4 if atlas_sz == 2048 else 0,
            0x04,  # TEX_FLAG_IS_GIF
            atlas_sz, atlas_sz, atlas_sz, atlas_sz,
            [[(atlas_sz, atlas_sz, encode_dxt5(atlas_src, atlas_sz, atlas_sz) if atlas_sz == 2048 else atlas_src, True)]],
            container_magic="TEXB0003",
            spritesheet=(cell, cell, frames),
        )
        write_file(tex_dir / f"spritesheet_16f_{atlas_sz}.tex", tex_sprite)

    # 2. Model (sample.mdl)
    mdl_bytes = build_sample_mdl()
    write_file(DATA / "sample.mdl", mdl_bytes)

    # 3. Scene & project (scene/)
    scene_jsonc, project_obj = build_scene_jsonc(rng)
    write_file(DATA / "scene" / "scene.json", scene_jsonc)
    write_file(DATA / "scene" / "project.json", json.dumps(project_obj, indent=2) + "\n")

    # 4. Shaders (shaders/)
    shaders, shader_manifest = build_shader_corpus()
    for rel, content in shaders.items():
        write_file(DATA / "shaders" / rel, content)
    write_file(DATA / "shaders" / "manifest.json", json.dumps(shader_manifest, indent=2) + "\n")

    # 5. Live2D clean-room fixture (live2d/)
    moc3_bytes = build_cleanroom_moc3()
    write_file(DATA / "live2d" / "sample.moc3", moc3_bytes)
    model3 = {
        "Version": 3,
        "FileReferences": {
            "Moc": "sample.moc3",
            "Textures": ["texture_00.png"],
            "Physics": "sample.physics3.json",
            "Motions": {"Idle": [{"File": "motions/idle.motion3.json"}]},
        },
        "Groups": [
            {"Target": "Parameter", "Name": "EyeBlink", "Ids": ["ParamEyeLOpen", "ParamEyeROpen"]},
            {"Target": "Parameter", "Name": "LipSync", "Ids": []},
        ],
        "HitAreas": [{"Name": "Head", "Id": "ArtMeshFace"}],
    }
    physics3 = {
        "Version": 3,
        "Meta": {"PhysicsSettingCount": 1, "TotalInputCount": 1, "TotalOutputCount": 1, "VertexCount": 2, "Fps": 60},
        "PhysicsSettings": [{
            "Id": "PhysicsSetting1",
            "Input": [{"Source": {"Target": "Parameter", "Id": "ParamAngleX"}, "Weight": 100.0, "Type": "X", "Reflect": False}],
            "Output": [{"Destination": {"Target": "Parameter", "Id": "ParamAngleZ"}, "VertexIndex": 1, "Scale": 1.0, "Weight": 50.0, "Type": "Angle", "Reflect": False}],
            "Vertices": [
                {"Position": {"X": 0.0, "Y": 0.0}, "Mobility": 1.0, "Delay": 1.0, "Acceleration": 1.0, "Radius": 0.0},
                {"Position": {"X": 0.0, "Y": 10.0}, "Mobility": 0.95, "Delay": 0.8, "Acceleration": 1.2, "Radius": 5.0},
            ],
            "Normalization": {"Position": {"Minimum": -10.0, "Default": 0.0, "Maximum": 10.0}, "Angle": {"Minimum": -10.0, "Default": 0.0, "Maximum": 10.0}},
        }],
    }
    write_file(DATA / "live2d" / "sample.model3.json", json.dumps(model3, indent=2) + "\n")
    write_file(DATA / "live2d" / "sample.physics3.json", json.dumps(physics3, indent=2) + "\n")

    # 6. SceneScript corpus (scripts/)
    for fname, code in build_scripts_corpus().items():
        write_file(DATA / "scripts" / fname, code)

    # 7. Audio PCM stream (audio/)
    pcm_bytes, audio_meta = build_audio_pcm()
    write_file(DATA / "audio" / "sine_peaks_48k_stereo_10s.f32", pcm_bytes)
    write_file(DATA / "audio" / "metadata.json", json.dumps(audio_meta, indent=2) + "\n")

    # 8. UI 500-item library index (ui/)
    ui_lib = build_ui_library(rng)
    write_file(DATA / "ui" / "library_500.json", json.dumps(ui_lib, indent=2) + "\n")

    # 9. sample.pkg (PKGV0002, 64+ entries, >= 4 MB)
    pkg_entries: list[tuple[str, bytes]] = [
        ("scene.json", scene_jsonc.encode("utf-8")),
        ("project.json", (json.dumps(project_obj, indent=2) + "\n").encode("utf-8")),
        ("models/sample_puppet.mdl", mdl_bytes),
        ("materials/models/puppet/body.json", json.dumps({"passes": [{"shader": "puppettexturechannels", "textures": ["materials/bg_rgba.tex"], "blending": "normal"}]}).encode("utf-8")),
        ("materials/models/puppet/channelmap.json", json.dumps({"passes": [{"shader": "puppettexturechannels", "textures": ["materials/mask_rg88.tex"], "blending": "additive"}]}).encode("utf-8")),
        ("materials/bg_rgba.tex", tex_rgba_1024),
        ("materials/bg_rgba_256.tex", tex_rgba_raw),
        ("materials/mask_rg88.tex", tex_rg88),
        ("materials/dxt1.tex", tex_dxt1),
        ("materials/dxt3.tex", tex_dxt3),
        ("materials/dxt5_v3.tex", tex_dxt5_lz4_v3),
        ("materials/dxt5_v4.tex", tex_dxt5_lz4_v4),
        (r"materials\backslash_norm.tex", tex_rgba_raw[:1024]),
    ]
    # Add shaders (56 files: 2 headers + 27*2 vert/frag) => total 69 entries!
    for rel, content in shaders.items():
        pkg_entries.append((f"shaders/{rel}", content.encode("utf-8")))
    # Ensure total archive >= 4 MB (rgba_1024 alone is ~4.19 MB!)
    pkg_bytes = build_pkg("PKGV0002", pkg_entries)
    assert len(pkg_entries) >= 64, f"expected >= 64 pkg entries, got {len(pkg_entries)}"
    assert len(pkg_bytes) >= 4 * 1024 * 1024, f"expected >= 4 MB pkg, got {len(pkg_bytes)}"
    write_file(DATA / "sample.pkg", pkg_bytes)

    # 10. Video wallpaper fixtures (1080p30 / 1080p60 H.264 yuv420p) via ffmpeg when available.
    ffmpeg = shutil.which("ffmpeg")
    video_dir = DATA / "video"
    video_dir.mkdir(parents=True, exist_ok=True)
    for fps in (30, 60):
        out_mp4 = video_dir / f"clip_1080p{fps}.mp4"
        if ffmpeg and not out_mp4.exists():
            cmd = [
                ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
                "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=%d:duration=12" % fps,
                "-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p",
                "-f", "mp4", "-movflags", "+faststart", str(out_mp4),
            ]
            try:
                subprocess.run(cmd, check=True, timeout=180)
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
                if out_mp4.exists(): out_mp4.unlink()

    # Summary report
    print(f"  sample.pkg: {len(pkg_entries)} entries, {len(pkg_bytes):,} bytes")
    print(f"  sample.mdl: {len(mdl_bytes):,} bytes")
    print(f"  live2d/sample.moc3: {len(moc3_bytes):,} bytes")
    print(f"  shaders/: {len(shader_manifest['shaders'])} shaders ({len(shaders)} files)")
    print(f"  audio/: {len(pcm_bytes):,} bytes ({audio_meta['frames']:,} stereo frames)")
    print(f"  ui/library_500.json: {ui_lib['count']} items")
    print("Done.")


if __name__ == "__main__":
    main()
