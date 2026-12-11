"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
import math
import struct
import numpy as np

import build_agy_m3_neck_and_sculpt_basis as m3b
from nif_skin_layout_v15 import layout as nif_layout

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))


MALE_CANON_HEAD_SCALE = 0.868
MALE_CANON_DZ_EXTRA = 0.52

def smoothstep_arr(e0: float | np.ndarray, e1: float | np.ndarray, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / np.maximum(e1 - e0, 1e-8), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def compute_smooth_normals_and_tangents(
    pos: np.ndarray, uv_top: np.ndarray, tris: np.ndarray, provided_nrm: np.ndarray | None = None
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    p = np.asarray(pos, dtype=np.float64)
    uv = np.asarray(uv_top, dtype=np.float64)
    f = np.asarray(tris, dtype=np.int32)
    p0, p1, p2 = p[f[:, 0]], p[f[:, 1]], p[f[:, 2]]
    e1, e2 = p1 - p0, p2 - p0

    if provided_nrm is None:
        fn = np.cross(e1, e2)
        vn = np.zeros_like(p)
        np.add.at(vn, f[:, 0], fn)
        np.add.at(vn, f[:, 1], fn)
        np.add.at(vn, f[:, 2], fn)
        nl = np.linalg.norm(vn, axis=1, keepdims=True)
        bad = (nl[:, 0] < 1e-10)
        vn[bad] = np.array([0.0, 0.0, 1.0])
        nl = np.maximum(nl, 1e-10)
        N = vn / nl
    else:
        N = np.asarray(provided_nrm, dtype=np.float64)
        nl = np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-10)
        N = N / nl

    duv1 = uv[f[:, 1]] - uv[f[:, 0]]
    duv2 = uv[f[:, 2]] - uv[f[:, 0]]
    det = duv1[:, 0] * duv2[:, 1] - duv1[:, 1] * duv2[:, 0]
    safe = np.abs(det) > 1e-10
    inv_d = np.where(safe, 1.0 / np.where(safe, det, 1.0), 0.0)[:, None]
    ft = (e1 * duv2[:, 1:2] - e2 * duv1[:, 1:2]) * inv_d
    fb = (e2 * duv1[:, 0:1] - e1 * duv2[:, 0:1]) * inv_d

    vt = np.zeros_like(p)
    vb = np.zeros_like(p)
    np.add.at(vt, f[:, 0], ft)
    np.add.at(vt, f[:, 1], ft)
    np.add.at(vt, f[:, 2], ft)
    np.add.at(vb, f[:, 0], fb)
    np.add.at(vb, f[:, 1], fb)
    np.add.at(vb, f[:, 2], fb)

    vt = vt - N * np.sum(N * vt, axis=1, keepdims=True)
    tl = np.linalg.norm(vt, axis=1, keepdims=True)
    fallback_t = np.cross(N, np.array([[0.0, 0.0, 1.0]]))
    fb_mask = np.linalg.norm(fallback_t, axis=1) < 1e-4
    fallback_t[fb_mask] = np.cross(N[fb_mask], np.array([[1.0, 0.0, 0.0]]))
    fallback_t /= np.maximum(np.linalg.norm(fallback_t, axis=1, keepdims=True), 1e-8)
    T = np.where(tl > 1e-8, vt / np.maximum(tl, 1e-8), fallback_t)

    vb = vb - N * np.sum(N * vb, axis=1, keepdims=True) - T * np.sum(T * vb, axis=1, keepdims=True)
    bl = np.linalg.norm(vb, axis=1, keepdims=True)
    B = np.where(bl > 1e-8, vb / np.maximum(bl, 1e-8), np.cross(N, T))
    return N.astype(np.float32), T.astype(np.float32), B.astype(np.float32)


def pack_sse_nif_from_sections(
    header_line_and_ver: bytes,
    exports: list[str],
    types: list[str],
    block_type_indices: list[int],
    strings: list[str],
    groups: list[int],
    block_payloads: list[bytes],
    footer_roots: list[int],
) -> bytes:
    out = bytearray(header_line_and_ver)
    struct.pack_into("<I", out, len(out) - 8, len(block_payloads))
    for ex in exports:
        eb = ex.encode("utf-8") + b"\x00"
        out += struct.pack("<B", len(eb)) + eb
    out += struct.pack("<H", len(types))
    for t in types:
        tb = t.encode("utf-8")
        out += struct.pack("<I", len(tb)) + tb
    out += struct.pack(f"<{len(block_payloads)}H", *block_type_indices)
    out += struct.pack(f"<{len(block_payloads)}I", *[len(b) for b in block_payloads])
    max_slen = max((len(s.encode("utf-8")) for s in strings), default=0)
    out += struct.pack("<II", len(strings), max_slen)
    for s in strings:
        sb = s.encode("utf-8")
        out += struct.pack("<I", len(sb)) + sb
    out += struct.pack("<I", len(groups))
    if groups:
        out += struct.pack(f"<{len(groups)}I", *groups)
    for b in block_payloads:
        out += b
    out += struct.pack("<I", len(footer_roots))
    if footer_roots:
        out += struct.pack(f"<{len(footer_roots)}i", *footer_roots)
    return bytes(out)


def split_sse_nif_sections(nif_path: Path) -> dict:
    data = nif_path.read_bytes()
    l = nif_layout(nif_path)
    nl = data.index(b"\n") + 1
    header_line_and_ver = data[: nl + 17]
    at = nl + 17
    for _ in range(3):
        at += 1 + data[at]
    nt = struct.unpack_from("<H", data, at)[0]
    at += 2
    types = []
    for _ in range(nt):
        n = struct.unpack_from("<I", data, at)[0]
        at += 4
        types.append(data[at : at + n].decode("utf-8"))
        at += n
    count = len(l["blocks"])
    block_type_indices = list(struct.unpack_from(f"<{count}H", data, at))
    at += 2 * count + 4 * count
    ns = struct.unpack_from("<I", data, at)[0]
    at += 8
    for _ in range(ns):
        n = struct.unpack_from("<I", data, at)[0]
        at += 4 + n
    ng = struct.unpack_from("<I", data, at)[0]
    at += 4
    groups = list(struct.unpack_from(f"<{ng}I", data, at)) if ng else []
    payloads = [bytearray(data[b["offset"] : b["offset"] + b["size"]]) for b in l["blocks"]]
    return {
        "header_line_and_ver": header_line_and_ver,
        "exports": l["exports"],
        "types": types,
        "block_type_indices": block_type_indices,
        "strings": list(l["strings"]),
        "groups": groups,
        "payloads": payloads,
        "footer_roots": list(l["footer_roots"]),
    }


def build_surface_skin_partition_bytes(
    template_shape_bytes: bytes,
    pos: np.ndarray,
    uv_top: np.ndarray,
    nrm: np.ndarray,
    tris: np.ndarray,
    weights_nb: np.ndarray,
    bone_world_list: list[np.ndarray],
) -> tuple[bytes, bytes, bytes]:
    nv = len(pos)
    nt = len(tris)
    nb = len(bone_world_list)
    assert nv <= 65535 and nt <= 65535 and weights_nb.shape == (nv, nb)

    pos32 = np.asarray(pos, dtype=np.float32)
    uv32 = np.asarray(uv_top, dtype=np.float32)
    tris16 = np.asarray(tris, dtype="<u2")
    N, T_u, B_v = compute_smooth_normals_and_tangents(pos32, uv32, tris, provided_nrm=nrm)

    # Smooth longitudinal strand tangent B_v (dP/dv) along connected card topology to eliminate
    # per-triangle UV-seam highlight breakup in Creation Engine & Community Shaders Hair Specular!
    B_sm = B_v.astype(np.float64).copy()
    T_sm = T_u.astype(np.float64).copy()
    N_64 = N.astype(np.float64)
    for _ in range(2):
        acc = B_sm * 2.0
        cnt = np.full((nv, 1), 2.0, dtype=np.float64)
        for c0, c1 in ((0, 1), (1, 2), (2, 0)):
            ia, ib = tris[:, c0], tris[:, c1]
            same = (np.sum(B_sm[ia] * B_sm[ib], axis=1, keepdims=True) > 0.25).astype(np.float64)
            np.add.at(acc, ia, B_sm[ib] * same)
            np.add.at(acc, ib, B_sm[ia] * same)
            np.add.at(cnt, ia, same)
            np.add.at(cnt, ib, same)
        cand_b = acc / cnt
        cand_b = cand_b - N_64 * np.sum(N_64 * cand_b, axis=1, keepdims=True)
        blen = np.linalg.norm(cand_b, axis=1, keepdims=True)
        valid_b = blen[:, 0] > 1e-6
        B_sm[valid_b] = cand_b[valid_b] / blen[valid_b]
    T_ortho = np.cross(N_64, B_sm)
    tlen = np.linalg.norm(T_ortho, axis=1, keepdims=True)
    valid_t = tlen[:, 0] > 1e-6
    T_ortho[valid_t] /= tlen[valid_t]
    flip_t = np.sum(T_ortho * T_sm, axis=1, keepdims=True) < 0.0
    T_sm[valid_t] = np.where(flip_t[valid_t], -T_ortho[valid_t], T_ortho[valid_t])
    T_u = T_sm.astype(np.float32)
    B_v = B_sm.astype(np.float32)

    n_ex = struct.unpack_from("<I", template_shape_bytes, 4)[0]
    hdr_len = 8 + 4 * n_ex + 116
    sh_hdr = bytearray(template_shape_bytes[:hdr_len])
    sphere_off = 8 + 4 * n_ex + 64
    center = 0.5 * (pos32.min(axis=0) + pos32.max(axis=0))
    rad = float(np.linalg.norm(pos32 - center[None, :], axis=1).max()) + 0.5
    struct.pack_into("<4f", sh_hdr, sphere_off, float(center[0]), float(center[1]), float(center[2]), rad)
    nt_nv_off = 8 + 4 * n_ex + 100
    struct.pack_into("<HHIII", sh_hdr, nt_nv_off, nt, nv, 0, 0, nv * 16)
    dyn = np.empty((nv, 4), dtype="<f4")
    dyn[:, :3] = pos32
    # Creation Engine Lighting.hlsl / raw47 contract: bitangent_named_in_nif = T_u (dP/du), tangent_named_in_nif = B_v (dP/dv)
    dyn[:, 3] = T_u[:, 0]
    bs_shape_bytes = bytes(sh_hdr) + dyn.tobytes()

    k_top = min(nb, 4)
    order_k = np.argsort(-weights_nb, axis=1)[:, :k_top]
    wk = np.take_along_axis(weights_nb, order_k, axis=1).astype(np.float64)
    bk = np.where(wk > 0.0, order_k, 0).astype(np.uint8)
    wk = np.where(wk > 0.0, wk, 0.0)
    w4 = np.zeros((nv, 4), dtype=np.float64)
    b4 = np.zeros((nv, 4), dtype=np.uint8)
    w4[:, :k_top] = wk
    b4[:, :k_top] = bk
    wsum = np.maximum(w4.sum(axis=1, keepdims=True), 1e-8)
    w4 /= wsum
    w4_f16 = w4.astype("<f2")
    w4_f32 = w4.astype("<f4")

    sd_out = bytearray()
    sd_out += struct.pack("<13fIB", 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, nb, 1)
    for bi in range(nb):
        inv_bw = np.linalg.inv(bone_world_list[bi])
        rot_f = inv_bw[:3, :3].astype(np.float32).ravel()
        tr_f = inv_bw[:3, 3].astype(np.float32)
        nz_idx = np.flatnonzero(weights_nb[:, bi] > 0.0)
        if len(nz_idx) > 0:
            pts_b = (pos32[nz_idx].astype(np.float64) @ inv_bw[:3, :3].T) + inv_bw[:3, 3]
            bc = 0.5 * (pts_b.min(axis=0) + pts_b.max(axis=0))
            br = float(np.linalg.norm(pts_b - bc[None, :], axis=1).max()) + 0.1
        else:
            bc = tr_f
            br = 0.0
        sd_out += struct.pack(
            "<9f3ff4fH",
            *rot_f,
            float(tr_f[0]),
            float(tr_f[1]),
            float(tr_f[2]),
            1.0,
            float(bc[0]),
            float(bc[1]),
            float(bc[2]),
            float(br),
            len(nz_idx),
        )
        if len(nz_idx) > 0:
            vw_rec = np.empty(len(nz_idx), dtype=[("v", "<u2"), ("w", "<f4")])
            vw_rec["v"] = nz_idx.astype("<u2")
            vw_rec["w"] = weights_nb[nz_idx, bi].astype("<f4")
            sd_out += vw_rec.tobytes()

    vdesc = 0x0047A00043210047
    stride = 28
    vstream = np.empty((nv, stride), dtype=np.uint8)
    vstream[:, 0:4] = uv32.astype("<f2").view(np.uint8).reshape(nv, 4)
    vstream[:, 4:7] = np.rint(np.clip((N * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
    vstream[:, 7] = np.rint(np.clip((T_u[:, 1] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
    vstream[:, 8:11] = np.rint(np.clip((B_v * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
    vstream[:, 11] = np.rint(np.clip((T_u[:, 2] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
    vstream[:, 12:16] = 255
    vstream[:, 16:24] = w4_f16.view(np.uint8).reshape(nv, 8)
    vstream[:, 24:28] = b4

    sp_out = bytearray()
    sp_out += struct.pack("<IIIQ", 1, nv * stride, stride, vdesc)
    sp_out += vstream.tobytes()
    bones_p = list(range(nb))
    sp_out += struct.pack(f"<5H{nb}H", nv, nt, nb, 0, 4, *bones_p)
    sp_out += b"\x01" + np.arange(nv, dtype="<u2").tobytes()
    sp_out += b"\x01" + w4_f32.tobytes()
    sp_out += b"\x01" + tris16.tobytes()
    sp_out += b"\x01" + b4.tobytes()
    sp_out += struct.pack("<BB", 0, 0) + struct.pack("<Q", vdesc)
    sp_out += tris16.tobytes()
    return bs_shape_bytes, bytes(sd_out), bytes(sp_out)


def pack_texture_set_bytes(diffuse_rel: str, normal_rel: str, num_slots: int = 9) -> bytes:
    out = bytearray(struct.pack("<I", num_slots))
    slots = [diffuse_rel, normal_rel] + [""] * (num_slots - 2)
    for s in slots:
        sb = s.encode("utf-8")
        out += struct.pack("<I", len(sb)) + sb
    return bytes(out)


def patch_scalp_shader_and_alpha(
    sh_blk: bytearray, alpha_blk: bytearray | None, tint_rgb: tuple[float, float, float]
) -> None:
    nex_s = struct.unpack_from("<I", sh_blk, 8)[0]
    off_s = 12 + 4 * nex_s + 4
    sf1, _ = struct.unpack_from("<II", sh_blk, off_s)
    sf2 = 0x000080A1
    gloss = 42.0
    spec_str = 0.35
    struct.pack_into("<II", sh_blk, off_s, sf1, sf2)
    struct.pack_into("<f", sh_blk, off_s + 8 + 12 * 4, gloss)
    struct.pack_into("<f", sh_blk, off_s + 8 + 16 * 4, spec_str)
    if len(sh_blk) >= 112:
        struct.pack_into("<3f", sh_blk, 100, float(tint_rgb[0]), float(tint_rgb[1]), float(tint_rgb[2]))

    if alpha_blk is not None:
        nex_a = struct.unpack_from("<I", alpha_blk, 4)[0]
        off_a = 8 + 4 * nex_a + 4
        struct.pack_into("<HB", alpha_blk, off_a, 0x12ED, 8)


def build_standalone_scalp_nif_and_tri(
    template_scalp_nif: Path,
    template_scalp_tri: Path,
    out_nif: Path,
    out_tri: Path,
    root_name: str,
    shape_name: str,
    scalp_pos: np.ndarray,
    diffuse_rel_win: str,
    normal_rel_win: str,
    tint_rgb: tuple[float, float, float],
    morph_scale_factor: float = 1.0,
) -> None:
    tmp_nif = out_nif.with_suffix(".tmp.nif")
    m3b.patch_nif_shape_positions(template_scalp_nif, tmp_nif, {"DCF129_Scalp": scalp_pos})
    sec = split_sse_nif_sections(tmp_nif)
    tmp_nif.unlink(missing_ok=True)

    sec["strings"][0] = root_name
    sec["strings"][4] = shape_name
    scalp_alpha_blk = sec["payloads"][10] if len(sec["payloads"]) > 10 else None
    patch_scalp_shader_and_alpha(sec["payloads"][8], scalp_alpha_blk, tint_rgb)
    sec["payloads"][9] = bytearray(pack_texture_set_bytes(diffuse_rel_win, normal_rel_win, num_slots=9))

    out_nif.parent.mkdir(parents=True, exist_ok=True)
    out_nif.write_bytes(
        pack_sse_nif_from_sections(
            sec["header_line_and_ver"],
            sec["exports"],
            sec["types"],
            sec["block_type_indices"],
            sec["strings"],
            sec["groups"],
            [bytes(p) for p in sec["payloads"]],
            sec["footer_roots"],
        )
    )
    parsed = m3b.parse_sse_skinned_nif(out_nif)
    assert len(parsed) == 1 and parsed[0]["name"] == shape_name and parsed[0]["nv"] == len(scalp_pos)
    m3b.patch_tri_positions_and_morph_scale(template_scalp_tri, out_tri, scalp_pos, morph_scale_factor)


