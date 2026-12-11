"""Bake cornea and tear-film surfaces from the actual final eyelids and eyeshell."""
from pathlib import Path
import math
import struct
import subprocess
import tempfile
import numpy as np
from scipy.ndimage import gaussian_filter, distance_transform_edt
from eye_color import smoothstep
import build_agy_m1_materials_and_subparts as m1
from metahead_compiler import build_color_mips

def skin_scattering_map(weights) -> np.ndarray:
    sz = len(weights)
    front, ear_w = weights.transpose(2, 0, 1)
    yy, xx = np.mgrid[0:sz, 0:sz].astype(np.float32)
    u = (xx + 0.5) / float(sz)
    v = (yy + 0.5) / float(sz)
    cheek_w = np.exp(-(((u - 0.365) / 0.085) ** 2 + ((v - 0.465) / 0.068) ** 2)) + np.exp(-(((u - 0.635) / 0.085) ** 2 + ((v - 0.465) / 0.068) ** 2))
    lip_w = np.exp(-(((u - 0.5) / 0.062) ** 2 + ((v - 0.585) / 0.032) ** 2))
    dorsum_w = np.exp(-(((u - 0.5) / 0.035) ** 2 + ((v - 0.41) / 0.07) ** 2)) * 0.55
    face_w = np.exp(-(((u - 0.5) / 0.24) ** 2 + ((v - 0.46) / 0.22) ** 2))
    neck_guard = front * (1.0 - smoothstep(0.75, 0.86, v))
    soft_r = 12.0 + (11.0 * face_w + 18.0 * cheek_w + 22.0 * lip_w + 10.0 * dorsum_w) * neck_guard + 48.0 * ear_w
    soft_g = 7.0 + (5.0 * face_w + 6.5 * cheek_w + 7.5 * lip_w + 4.0 * dorsum_w) * neck_guard + 19.0 * ear_w
    soft_b = 6.0 + (4.0 * face_w + 4.8 * cheek_w + 5.5 * lip_w + 3.0 * dorsum_w) * neck_guard + 13.5 * ear_w
    channels = [gaussian_filter(channel, sigma=6.5 * sz / 512) for channel in (soft_r, soft_g, soft_b)]
    return np.dstack([*channels, np.full((sz, sz), 255)]).round().clip(0, 255).astype(np.uint8)


def write_eye_surfaces(out_sub_dir: Path, face, shell) -> None:
    out_sub_dir.mkdir(parents=True, exist_ok=True)
    sz = 512
    yy, xx = np.mgrid[0:sz, 0:sz].astype(np.float32)
    u, v = (xx + 0.5) / sz, (yy + 0.5) / sz
    r_uv = np.hypot(u - 0.5, v - 0.5)
    w_cornea = 1.0 - smoothstep(0.162, 0.198, r_uv)
    w_sclera_wet = (1.0 - smoothstep(0.198, 0.365, r_uv)) * (1.0 - w_cornea)
    w_fornix = (1.0 - smoothstep(0.365, 0.485, r_uv)) * (1.0 - w_cornea - w_sclera_wet)
    mask_val = np.clip(194.0 * w_cornea + 12.0 * w_sclera_wet + 4.0 * w_fornix + 2.0, 2.0, 200.0)
    emask_u8 = np.rint(mask_val).astype(np.uint8)
    emask_rgba = np.dstack([emask_u8, emask_u8, emask_u8, np.full((sz, sz), 255, dtype=np.uint8)])
    m1.compress_bc7_from_levels(build_color_mips(emask_rgba, linear_rgb=False), out_sub_dir / 'EyeMask.dds', alpha_weight=1.0)
    import eye_barycentric_and_blink_solver as ebs
    tm_occ = ebs.load_eye_topo_masks()
    f_canon_pos = face['pos']
    es_pos0, es_tris0, es_uv_p = shell['pos'], shell['tris'], shell['uv']
    es_uv_f = es_tris0
    es_nf = len(es_tris0)
    up_l3 = tm_occ['lid_rim_ring3_left_upper']
    lo_l3 = tm_occ['lid_rim_ring3_left_lower']
    med_lat_l = tm_occ['canthus_left_medial_lateral']
    uo_l = np.argsort(f_canon_pos[up_l3, 0])
    lo_l = np.argsort(f_canon_pos[lo_l3, 0])
    xu_l, zu_l = (f_canon_pos[up_l3[uo_l], 0], f_canon_pos[up_l3[uo_l], 2])
    xl_l, zl_l = (f_canon_pos[lo_l3[lo_l], 0], f_canon_pos[lo_l3[lo_l], 2])
    x_med_l = float(f_canon_pos[int(med_lat_l[0]), 0])
    x_lat_l = float(f_canon_pos[int(med_lat_l[1]), 0])
    occ_grid = np.zeros((sz, sz), dtype=np.float32)
    hit_grid = np.zeros((sz, sz), dtype=bool)
    for ti in range(es_nf):
        v0, v1, v2 = (int(es_tris0[ti, 0]), int(es_tris0[ti, 1]), int(es_tris0[ti, 2]))
        if es_pos0[v0, 0] >= 0.0 and es_pos0[v1, 0] >= 0.0:
            continue
        t0, t1, t2 = (es_uv_p[es_uv_f[ti, 0]], es_uv_p[es_uv_f[ti, 1]], es_uv_p[es_uv_f[ti, 2]])
        ix0 = max(0, int(np.floor(min(t0[0], t1[0], t2[0]) * sz)) - 1)
        ix1 = min(sz - 1, int(np.ceil(max(t0[0], t1[0], t2[0]) * sz)) + 1)
        iy0 = max(0, int(np.floor(min(t0[1], t1[1], t2[1]) * sz)) - 1)
        iy1 = min(sz - 1, int(np.ceil(max(t0[1], t1[1], t2[1]) * sz)) + 1)
        if ix1 < ix0 or iy1 < iy0:
            continue
        uq = u[iy0:iy1 + 1, ix0:ix1 + 1]
        vq = v[iy0:iy1 + 1, ix0:ix1 + 1]
        den = (t1[0] - t0[0]) * (t2[1] - t0[1]) - (t2[0] - t0[0]) * (t1[1] - t0[1])
        if abs(float(den)) < 1e-09:
            continue
        inv_d = 1.0 / float(den)
        b1 = ((uq - t0[0]) * (t2[1] - t0[1]) - (t2[0] - t0[0]) * (vq - t0[1])) * inv_d
        b2 = ((t1[0] - t0[0]) * (vq - t0[1]) - (uq - t0[0]) * (t1[1] - t0[1])) * inv_d
        b0 = 1.0 - b1 - b2
        inside = (b0 >= -0.002) & (b1 >= -0.002) & (b2 >= -0.002)
        if not np.any(inside):
            continue
        px = b0[inside] * es_pos0[v0, 0] + b1[inside] * es_pos0[v1, 0] + b2[inside] * es_pos0[v2, 0]
        pz = b0[inside] * es_pos0[v0, 2] + b1[inside] * es_pos0[v1, 2] + b2[inside] * es_pos0[v2, 2]
        z_top = np.interp(px, xu_l, zu_l)
        z_bot = np.interp(px, xl_l, zl_l)
        h_ap = np.maximum(z_top - z_bot, 0.16)
        s_ap = (z_top - pz) / h_ap
        t_c = np.clip((px - x_lat_l) / max(x_med_l - x_lat_l, 1e-05), 0.0, 1.0)
        w_up = (1.0 - smoothstep(-0.04, 0.46, s_ap)) ** 1.18
        w_lo = smoothstep(0.76, 1.04, s_ap) ** 1.3
        w_lat = (1.0 - smoothstep(0.0, 0.25, t_c)) ** 1.25
        w_med = smoothstep(0.73, 1.0, t_c) ** 1.22
        # Only the short-range contact at the eyelid belongs to this transparent shell.
        a_val = 0.23 * w_up + 0.055 * w_lo + (0.095 * w_lat + 0.085 * w_med) * (0.55 + 0.45 * w_up)
        sub_occ = occ_grid[iy0:iy1 + 1, ix0:ix1 + 1]
        sub_hit = hit_grid[iy0:iy1 + 1, ix0:ix1 + 1]
        sub_occ[inside] = np.maximum(sub_occ[inside], np.clip(a_val, 0.0, 0.30))
        sub_hit[inside] = True
    if np.any(hit_grid) and (not np.all(hit_grid)):
        _, idx_occ = distance_transform_edt(~hit_grid, return_indices=True)
        occ_grid = occ_grid[idx_occ[0], idx_occ[1]]
    occ_alpha = gaussian_filter(occ_grid, sigma=3.0) * 255.0
    occ_rgba = np.zeros((sz, sz, 4), dtype=np.uint8)
    occ_rgba[:, :, 0] = 12
    occ_rgba[:, :, 1] = 8
    occ_rgba[:, :, 2] = 7
    occ_rgba[:, :, 3] = np.rint(occ_alpha).astype(np.uint8)
    m1.compress_bc7_from_levels(build_color_mips(occ_rgba, linear_rgb=True), out_sub_dir / 'EyeOcclusion.dds', alpha_weight=8.0)
    csz = 256
    num_mips = 9

    def d3d_face_dirs(f_idx: int, n: int) -> np.ndarray:
        coords = 2.0 * (np.arange(n, dtype=np.float32) + 0.5) / n - 1.0
        s, t = np.meshgrid(coords, coords)
        if f_idx == 0:
            vec = np.stack([np.ones_like(s), -t, -s], axis=-1)
        elif f_idx == 1:
            vec = np.stack([-np.ones_like(s), -t, s], axis=-1)
        elif f_idx == 2:
            vec = np.stack([s, np.ones_like(s), -t], axis=-1)
        elif f_idx == 3:
            vec = np.stack([-s, -np.ones_like(s), -t], axis=-1)
        elif f_idx == 4:
            vec = np.stack([s, -t, np.ones_like(s)], axis=-1)
        else:
            vec = np.stack([-s, -t, -np.ones_like(s)], axis=-1)
        return vec / np.linalg.norm(vec, axis=-1, keepdims=True)
    softboxes = []
    for az_deg in (0.0, 90.0, 180.0, 270.0):
        az_m, el_m = (math.radians(az_deg + 19.0), math.radians(22.0))
        d_m = np.array([math.cos(el_m) * math.cos(az_m), math.cos(el_m) * math.sin(az_m), math.sin(el_m)], dtype=np.float32)
        softboxes.append(('key_catch', d_m, 0.068, 0.052, np.array([218.0, 212.0, 204.0], dtype=np.float32)))
        az_s, el_s = (math.radians(az_deg - 24.0), math.radians(-10.0))
        d_s = np.array([math.cos(el_s) * math.cos(az_s), math.cos(el_s) * math.sin(az_s), math.sin(el_s)], dtype=np.float32)
        softboxes.append(('fill_catch', d_s, 0.095, 0.065, np.array([76.0, 72.0, 68.0], dtype=np.float32)))
    face_payloads = []
    with tempfile.TemporaryDirectory() as td_c:
        td_cp = Path(td_c)
        up_ref = np.array([0.0, 0.0, 1.0], dtype=np.float32)
        for f_idx in range(6):
            dirs = d3d_face_dirs(f_idx, csz)
            sky_t = np.clip(dirs[:, :, 2] * 0.5 + 0.5, 0.0, 1.0)
            horiz = np.exp(-(dirs[:, :, 2] / 0.28) ** 2)
            hdr_lin = np.zeros((csz, csz, 3), dtype=np.float32)
            hdr_lin[:, :, 0] = 0.0002 + 0.0044 * sky_t ** 2.2 + 0.0018 * horiz
            hdr_lin[:, :, 1] = 0.0002 + 0.0046 * sky_t ** 2.2 + 0.0019 * horiz
            hdr_lin[:, :, 2] = 0.0003 + 0.005 * sky_t ** 2.2 + 0.002 * horiz
            for _kind, d_c, w_az, w_el, col_u8 in softboxes:
                right = np.cross(d_c, up_ref)
                right /= np.maximum(np.linalg.norm(right), 1e-06)
                up_l = np.cross(right, d_c)
                dot = np.sum(dirs * d_c[None, None, :], axis=-1)
                mask_front = dot > 0.55
                if not np.any(mask_front):
                    continue
                u_l = np.sum(dirs * right[None, None, :], axis=-1) / w_az
                v_l = np.sum(dirs * up_l[None, None, :], axis=-1) / w_el
                r_ell = np.hypot(u_l, v_l)
                inten = (1.0 - smoothstep(0.2, 1.15, r_ell)) * mask_front
                hdr_lin += inten[:, :, None] * m1.srgb_to_linear(col_u8)[None, None, :]
            base_rgb = m1.linear_to_srgb_u8(np.clip(hdr_lin, 0.0, 1.0))
            base_rgba = np.concatenate([base_rgb, np.full((csz, csz, 1), 255, dtype=np.uint8)], axis=2)
            mips = build_color_mips(base_rgba, linear_rgb=True)
            mips[-1][:, :, :3] = np.maximum(mips[-1][:, :, :3], np.array([6, 7, 9], dtype=np.uint8))
            f_rgba = td_cp / f'face_{f_idx}.dds'
            m1.write_rgba8_dds(f_rgba, mips)
            cp = subprocess.run([str(m1.TEXCONV), '-nologo', '-y', '-f', 'BC1_UNORM', '-m', str(num_mips), '-o', str(td_cp), str(f_rgba)], capture_output=True, text=True, encoding="mbcs", errors="replace", timeout=120)
            assert cp.returncode == 0, cp.stderr
            bc1_raw = (td_cp / f_rgba.name).read_bytes()
            hdr_len = 148 if bc1_raw[84:88] == b'DX10' else 128
            face_payloads.append(bc1_raw[hdr_len:])
    cube_hdr = bytearray(128)
    cube_hdr[:4] = b'DDS '
    struct.pack_into('<I', cube_hdr, 4, 124)
    struct.pack_into('<I', cube_hdr, 8, 135175)
    struct.pack_into('<II', cube_hdr, 12, csz, csz)
    struct.pack_into('<I', cube_hdr, 20, csz // 4 * (csz // 4) * 8)
    struct.pack_into('<I', cube_hdr, 28, num_mips)
    struct.pack_into('<II', cube_hdr, 76, 32, 4)
    cube_hdr[84:88] = b'DXT1'
    struct.pack_into('<II', cube_hdr, 108, 4198408, 65024)
    (out_sub_dir / 'EyeCubeMap.dds').write_bytes(bytes(cube_hdr) + b''.join(face_payloads))
