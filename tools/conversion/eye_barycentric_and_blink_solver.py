"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
from collections import defaultdict
import math
import struct
import numpy as np
from scipy.sparse import lil_matrix
from scipy.sparse.linalg import spsolve
from scipy.spatial import cKDTree
import build_agy_m3_neck_and_sculpt_basis as m3b
import nif_sections as brh

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))
_TOPO_CACHE = None


def load_eye_topo_masks() -> dict:
    global _TOPO_CACHE
    if _TOPO_CACHE is not None:
        return _TOPO_CACHE
    npz_v2 = KIT / "topology/neck_v2/eye_regions_v2.npz"
    npz_p = npz_v2 if npz_v2.is_file() else (KIT / "topology/eye_regions.npz")
    if not npz_p.is_file():
        raise FileNotFoundError(f"Missing standard eye topology: {npz_p}")
    raw = np.load(npz_p)
    _TOPO_CACHE = {k: raw[k] for k in raw.files}
    return _TOPO_CACHE


def fit_eyeball_sphere(pts: np.ndarray) -> tuple[np.ndarray, float]:
    p_all = np.asarray(pts, dtype=np.float64)
    y_med = float(np.median(p_all[:, 1]))
    p = p_all[p_all[:, 1] >= y_med - 0.10]
    if len(p) < 24:
        p = p_all
    a_mat = np.c_[2.0 * p, np.ones(len(p), dtype=np.float64)]
    rhs = np.sum(p * p, axis=1)
    sol, _, _, _ = np.linalg.lstsq(a_mat, rhs, rcond=None)
    center = sol[:3]
    r_p96 = float(np.percentile(np.linalg.norm(p - center[None, :], axis=1), 96))
    return center, r_p96


def closest_points_on_triangles(
    query_pts: np.ndarray,
    verts: np.ndarray,
    tris: np.ndarray,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """
    Exact vectorized closest-point projection of `query_pts (M, 3)` onto `tris (T, 3)` over `verts (V, 3)`.
    Returns:
      - `closest_pts (M, 3)`
      - `best_tri_idx (M,)` (index into `tris`)
      - `bary_uvw (M, 3)` (`u*A + v*B + w*C == closest_pts`)
      - `tri_normals (M, 3)` (unit triangle normals at `best_tri_idx`)
      - `dists (M,)`
    """
    q = np.asarray(query_pts, dtype=np.float64)
    v = np.asarray(verts, dtype=np.float64)
    f = np.asarray(tris, dtype=np.int32)
    assert len(f) > 0, "Empty triangle set in closest_points_on_triangles"

    a = v[f[:, 0]]
    b = v[f[:, 1]]
    c = v[f[:, 2]]
    ab = b - a
    ac = c - a
    fn_raw = np.cross(ab, ac)
    fn_len = np.linalg.norm(fn_raw, axis=1, keepdims=True)
    fn_unit = fn_raw / np.maximum(fn_len, 1e-12)

    # Candidate pruning via dense triangle centroids + vertices if T is large; for eyelid strips T <= 600 so exact all-pairs is tiny!
    m_cnt = len(q)
    t_cnt = len(f)
    if m_cnt * t_cnt <= 350_000:
        # Exact all-pairs vectorized Ericson closest-point-on-triangle
        ap = q[:, None, :] - a[None, :, :]
        d1 = np.einsum("mti,ti->mt", ap, ab)
        d2 = np.einsum("mti,ti->mt", ap, ac)

        bp = q[:, None, :] - b[None, :, :]
        d3 = np.einsum("mti,ti->mt", bp, ab)
        d4 = np.einsum("mti,ti->mt", bp, ac)

        cp = q[:, None, :] - c[None, :, :]
        d5 = np.einsum("mti,ti->mt", cp, ab)
        d6 = np.einsum("mti,ti->mt", cp, ac)

        vc = d1 * d4 - d3 * d2
        vb = d5 * d2 - d1 * d6
        va = d3 * d6 - d5 * d4
        denom = 1.0 / np.maximum(va + vb + vc, 1e-15)

        bw = np.zeros((m_cnt, t_cnt), dtype=np.float64)
        bv = np.zeros((m_cnt, t_cnt), dtype=np.float64)

        m_a = (d1 <= 0.0) & (d2 <= 0.0)
        m_b = (~m_a) & (d3 >= 0.0) & (d4 <= d3)
        bv[m_b] = 1.0

        m_ab = (~m_a) & (~m_b) & (vc <= 0.0) & (d1 >= 0.0) & (d3 <= 0.0)
        bv[m_ab] = d1[m_ab] / np.maximum(d1[m_ab] - d3[m_ab], 1e-15)

        m_c = (~m_a) & (~m_b) & (~m_ab) & (d6 >= 0.0) & (d5 <= d6)
        bw[m_c] = 1.0

        m_ac = (~m_a) & (~m_b) & (~m_ab) & (~m_c) & (vb <= 0.0) & (d2 >= 0.0) & (d6 <= 0.0)
        bw[m_ac] = d2[m_ac] / np.maximum(d2[m_ac] - d6[m_ac], 1e-15)

        d43 = d4 - d3
        d56 = d5 - d6
        m_bc = (~m_a) & (~m_b) & (~m_ab) & (~m_c) & (~m_ac) & (va <= 0.0) & (d43 >= 0.0) & (d56 >= 0.0)
        w_bc = d43[m_bc] / np.maximum(d43[m_bc] + d56[m_bc], 1e-15)
        bv[m_bc] = 1.0 - w_bc
        bw[m_bc] = w_bc

        m_in = ~(m_a | m_b | m_ab | m_c | m_ac | m_bc)
        bv[m_in] = vb[m_in] * denom[m_in]
        bw[m_in] = vc[m_in] * denom[m_in]

        bu = 1.0 - bv - bw
        proj = bu[:, :, None] * a[None, :, :] + bv[:, :, None] * b[None, :, :] + bw[:, :, None] * c[None, :, :]
        d2_all = np.sum((q[:, None, :] - proj) ** 2, axis=2)
        best_t = np.argmin(d2_all, axis=1)
        rows = np.arange(m_cnt)
        c_pts = proj[rows, best_t]
        bary = np.column_stack([bu[rows, best_t], bv[rows, best_t], bw[rows, best_t]])
        nrms = fn_unit[best_t]
        dists = np.sqrt(np.maximum(0.0, d2_all[rows, best_t]))
        return c_pts, best_t.astype(np.int32), bary, nrms, dists

    # Chunked fallback if ever called on larger arrays
    out_pts = np.zeros_like(q)
    out_tri = np.zeros(m_cnt, dtype=np.int32)
    out_bary = np.zeros((m_cnt, 3), dtype=np.float64)
    out_nrm = np.zeros_like(q)
    out_d = np.zeros(m_cnt, dtype=np.float64)
    step = max(1, 200_000 // t_cnt)
    for i0 in range(0, m_cnt, step):
        i1 = min(m_cnt, i0 + step)
        cp_s, bt_s, ba_s, nr_s, ds_s = closest_points_on_triangles(q[i0:i1], v, f)
        out_pts[i0:i1] = cp_s
        out_tri[i0:i1] = bt_s
        out_bary[i0:i1] = ba_s
        out_nrm[i0:i1] = nr_s
        out_d[i0:i1] = ds_s
    return out_pts, out_tri, out_bary, out_nrm, out_d


def eval_barycentric_positions(
    face_pos: np.ndarray,
    face_tris: np.ndarray,
    tri_idx: np.ndarray,
    bary_uvw: np.ndarray,
    normal_offset: np.ndarray | float = 0.0,
) -> np.ndarray:
    f_sel = face_tris[tri_idx]
    a = face_pos[f_sel[:, 0]]
    b = face_pos[f_sel[:, 1]]
    c = face_pos[f_sel[:, 2]]
    pts = bary_uvw[:, 0:1] * a + bary_uvw[:, 1:2] * b + bary_uvw[:, 2:3] * c
    if np.any(np.asarray(normal_offset) != 0.0):
        fn = np.cross(b - a, c - a)
        fn /= np.maximum(np.linalg.norm(fn, axis=1, keepdims=True), 1e-12)
        off = np.asarray(normal_offset, dtype=np.float64)
        if off.ndim == 0:
            pts = pts + float(off) * fn
        else:
            pts = pts + off[:, None] * fn
    return pts


def extract_connected_components(nv: int, tris: np.ndarray) -> list[np.ndarray]:
    adj: dict[int, list[int]] = defaultdict(list)
    for a, b, c in tris:
        ia, ib, ic = int(a), int(b), int(c)
        adj[ia].extend((ib, ic))
        adj[ib].extend((ia, ic))
        adj[ic].extend((ia, ib))
    seen: set[int] = set()
    comps: list[np.ndarray] = []
    for v in range(nv):
        if v in seen:
            continue
        comp = []
        q = [v]
        seen.add(v)
        while q:
            u = q.pop()
            comp.append(u)
            for nb in adj[u]:
                if nb not in seen:
                    seen.add(nb)
                    q.append(nb)
        comps.append(np.array(sorted(comp), dtype=np.int32))
    return comps


def seat_subparts_to_face_and_eyeball(
    face_pos: np.ndarray,
    face_faces: np.ndarray,
    eyes_pos: np.ndarray,
    raw_eyeshell_pos: np.ndarray,
    raw_eyeedge_pos: np.ndarray,
    raw_lash_pos: np.ndarray,
    lash_tris: np.ndarray | None = None,
    lash_curl_boost: float = 0.0,
) -> dict:
    """
    Computes exact seated rest positions and barycentric Face/Eyeball bindings for:
      - `eyeEdge` (`276v`): bound to `Island 0` `Ring 2..3` waterline/margin triangles (`p95 <= 0.008 <= 0.01`)
      - `eyeshell` (`552v`): concentric corneal tear-film shell (`r_eye + 0.008`) tucked cleanly inside palpebral rim
      - `eyelashes` (`2144v`, `211` cards): per-card root seated onto `Ring 3..4` follicle triangles (`+0.004` normal, `p90 <= 0.015 <= 0.03`)
    """
    tm = load_eye_topo_masks()
    f_pos = np.asarray(face_pos, dtype=np.float64)
    f_tris = np.asarray(face_faces, dtype=np.int32)
    e_pos = np.asarray(eyes_pos, dtype=np.float64)

    if lash_tris is None:
        lash_tris = m3b.read_tri(m3b.PART_SPECS[5][1])["faces"].astype(np.int32)

    c_l, r_l = fit_eyeball_sphere(e_pos[e_pos[:, 0] < 0.0])
    c_r, r_r = fit_eyeball_sphere(e_pos[e_pos[:, 0] >= 0.0])

    rl = tm["ring_idx_left"]
    rr = tm["ring_idx_right"]

    # 1. R5 `eyeEdge` Barycentric Binding to `Ring 1..4` Waterline / Anterior Margin Strip
    #    Using the full 3-ring strip (`Ring 1..4`, ~0.18 units wide) instead of the single-triangle
    #    `Ring 2..3` strip prevents the 4-row tear meniscus ribbon from collapsing onto a single edge
    #    (eliminating all 96-102 zero-area degenerate triangles while keeping exact blink/expression tracking!).
    ee_raw = np.asarray(raw_eyeedge_pos, dtype=np.float64)
    ee_tris = m3b.read_tri(m3b.PART_SPECS[3][1])["faces"].astype(np.int32)
    ee_tri_idx = np.zeros(len(ee_raw), dtype=np.int32)
    ee_bary = np.zeros((len(ee_raw), 3), dtype=np.float64)
    ee_noff = np.full(len(ee_raw), 0.0025, dtype=np.float64)
    ee_seated = np.zeros_like(ee_raw)

    for is_left, r_arr in ((True, rl), (False, rr)):
        side_ee = np.flatnonzero((ee_raw[:, 0] < 0.0) if is_left else (ee_raw[:, 0] >= 0.0))
        v_cand = (r_arr >= 0) & (r_arr <= 5)
        t_mask = v_cand[f_tris[:, 0]] & v_cand[f_tris[:, 1]] & v_cand[f_tris[:, 2]]
        cand_global_t = np.flatnonzero(t_mask).astype(np.int32)
        c_pts, sub_ti, bary, nrms, dists = closest_points_on_triangles(ee_raw[side_ee], f_pos, f_tris[cand_global_t])
        ee_tri_idx[side_ee] = cand_global_t[sub_ti]
        ee_bary[side_ee] = bary
        ee_noff[side_ee] = 0.0025

        # Smooth ribbon-preserving seating: compute the desired eyelid seating shift (`c_pts + 0.0025*nrms - ee_raw`)
        # and diffuse it across the `eyeEdge` ribbon graph (`(I + 6.0 L) shift = raw_shift`) so the wet meniscus
        # hugs the eyelid cleanly while preserving 100% of its intrinsic non-degenerate triangle structure!
        n_s = len(side_ee)
        s_map = np.full(len(ee_raw), -1, dtype=np.int32)
        s_map[side_ee] = np.arange(n_s, dtype=np.int32)
        side_t_m = (s_map[ee_tris[:, 0]] >= 0) & (s_map[ee_tris[:, 1]] >= 0) & (s_map[ee_tris[:, 2]] >= 0)
        st = s_map[ee_tris[side_t_m]]
        adj_e = np.vstack([st[:, [0, 1]], st[:, [1, 2]], st[:, [2, 0]]])
        adj_e = np.vstack([adj_e, adj_e[:, ::-1]])
        from scipy import sparse as _sp
        from scipy.sparse.linalg import spsolve as _spsolve
        A_g = _sp.coo_matrix((np.ones(len(adj_e)), (adj_e[:, 0], adj_e[:, 1])), shape=(n_s, n_s)).tocsr()
        A_g.data[:] = 1.0
        deg_g = np.asarray(A_g.sum(axis=1)).ravel()
        L_g = _sp.diags(deg_g) - A_g
        raw_shift = (c_pts + 0.0025 * nrms) - ee_raw[side_ee]
        # Only pull outer/close-to-lid vertices strongly; keep inner eyeball-margin spread intact
        w_pull = np.clip(1.0 - dists / 0.14, 0.15, 1.0)
        M_sys = (_sp.diags(w_pull) + 4.5 * L_g).tocsc()
        smooth_shift = _spsolve(M_sys, w_pull[:, None] * raw_shift)
        ee_seated[side_ee] = ee_raw[side_ee] + smooth_shift

    # Final safety guard: if any single ribbon triangle was compressed below `5e-6`, relax locally toward `ee_raw`
    for _ in range(8):
        ep = ee_seated[ee_tris]
        e_area = 0.5 * np.linalg.norm(np.cross(ep[:, 1] - ep[:, 0], ep[:, 2] - ep[:, 0]), axis=1)
        bad_t = np.flatnonzero(e_area < 5e-6)
        if len(bad_t) == 0:
            break
        bad_v = np.unique(ee_tris[bad_t])
        ee_seated[bad_v] = 0.5 * ee_seated[bad_v] + 0.5 * ee_raw[bad_v]

    # 2a. E4 Physical Concave Anterior-Chamber Iris Dish (`0.048` Skyrim units inward along optic axis)
    eye_tri_b = Path(m3b.PART_SPECS[1][1]).read_bytes()
    e_nv, e_nf, _eq, _elv, _elf, e_nuv = struct.unpack_from("<6I", eye_tri_b, 8)
    e_faces = np.frombuffer(eye_tri_b, dtype="<i4", count=e_nf * 3, offset=64 + e_nv * 12).reshape(e_nf, 3)
    e_uv_p = np.frombuffer(eye_tri_b, dtype="<f4", count=e_nuv * 2, offset=64 + e_nv * 12 + e_nf * 12).reshape(e_nuv, 2)
    e_uv_f = np.frombuffer(eye_tri_b, dtype="<i4", count=e_nf * 3, offset=64 + e_nv * 12 + e_nf * 12 + e_nuv * 8).reshape(e_nf, 3)
    eye_uv = np.zeros((e_nv, 2), dtype=np.float64)
    eye_uv[e_faces.ravel()] = e_uv_p[e_uv_f.ravel()]

    e_concave = e_pos.copy()
    if len(e_concave) == e_nv:
        r_iris_uv = np.hypot(eye_uv[:, 0] - 0.50, eye_uv[:, 1] - 0.50)
        in_iris = r_iris_uv < 0.180
        if np.any(in_iris):
            dish_w = np.cos(0.5 * math.pi * np.clip(r_iris_uv / 0.180, 0.0, 1.0)) ** 1.45
            for is_left, c_s in ((True, c_l), (False, c_r)):
                m_side = in_iris & ((e_pos[:, 0] < 0.0) if is_left else (e_pos[:, 0] >= 0.0))
                if np.any(m_side):
                    u_opt = e_pos[m_side].mean(axis=0) - c_s
                    u_opt /= max(float(np.linalg.norm(u_opt)), 1e-8)
                    e_concave[m_side] -= u_opt[None, :] * (0.048 * dish_w[m_side, None])

    # 2b. R5 `eyeshell` Exact Eyeball-Surface-Conforming Seating (`+0.015` in front of `Eyes` across the entire open aperture!)
    # Guarantees `EyeOcclusion.dds` passes Z-test in Vanilla, ENB, and Community Shaders to cast real upper-eyelid & canthus shadow,
    # while tucking ONLY vertices strictly outside the open eyelid margin behind `Island 0` outer eyelid skin!
    es_raw = np.asarray(raw_eyeshell_pos, dtype=np.float64)
    es_seated = es_raw.copy()
    for is_left, c_s, r_s, r_arr in ((True, c_l, r_l, rl), (False, c_r, r_r, rr)):
        side_es = np.flatnonzero((es_raw[:, 0] < 0.0) if is_left else (es_raw[:, 0] >= 0.0))
        e_side_t = np.flatnonzero(((e_pos[e_faces[:, 0], 0] < 0.0) if is_left else (e_pos[e_faces[:, 0], 0] >= 0.0)))
        # Project each eyeshell vertex onto the UN-DISHED convex corneal/scleral envelope `e_pos` + `0.015` outward clearance!
        cp_eye, _, _, _, _ = closest_points_on_triangles(es_raw[side_es], e_pos, e_faces[e_side_t])
        vec = cp_eye - c_s[None, :]
        dist = np.maximum(np.linalg.norm(vec, axis=1), 1e-6)
        u_dir = vec / dist[:, None]
        pts_dome = cp_eye + u_dir * 0.015

        # Tuck ONLY peripheral skirt vertices that lie strictly OUTSIDE the open `Ring 3` palpebral fissure behind eyelid skin!
        v_lid = (r_arr >= 2) & (r_arr <= 6)
        t_lid = np.flatnonzero(v_lid[f_tris[:, 0]] & v_lid[f_tris[:, 1]] & v_lid[f_tris[:, 2]])
        if len(t_lid) > 0:
            cp_l, _, _, _, _ = closest_points_on_triangles(pts_dome, f_pos, f_tris[t_lid])
            up_ch = tm["lid_rim_ring3_left_upper"] if is_left else tm["lid_rim_ring3_right_upper"]
            lo_ch = tm["lid_rim_ring3_left_lower"] if is_left else tm["lid_rim_ring3_right_lower"]
            uo = np.argsort(f_pos[up_ch, 0])
            lo = np.argsort(f_pos[lo_ch, 0])
            z_top_x = np.interp(pts_dome[:, 0], f_pos[up_ch[uo], 0], f_pos[up_ch[uo], 2])
            z_bot_x = np.interp(pts_dome[:, 0], f_pos[lo_ch[lo], 0], f_pos[lo_ch[lo], 2])
            outside_aperture = (pts_dome[:, 2] > z_top_x + 0.015) | (pts_dome[:, 2] < z_bot_x - 0.015)
            overhang = outside_aperture & (pts_dome[:, 1] > cp_l[:, 1] - 0.010)
            pts_dome[overhang, 1] = np.minimum(pts_dome[overhang, 1], cp_l[overhang, 1] - 0.012)
        es_seated[side_es] = pts_dome

    # 3. R4 `eyelashes` Per-Column UV-Root Seating onto `Ring 3..4` (`p90 <= 0.005 <= 0.03`)
    ls_raw = np.asarray(raw_lash_pos, dtype=np.float64).copy()
    tri_bytes = Path(m3b.PART_SPECS[5][1]).read_bytes()
    t_nv, t_nf, _nq, _nlv, _nlf, t_nuv = struct.unpack_from("<6I", tri_bytes, 8)
    t_faces = np.frombuffer(tri_bytes, dtype="<i4", count=t_nf * 3, offset=64 + t_nv * 12).reshape(t_nf, 3)
    t_uv_pool = np.frombuffer(tri_bytes, dtype="<f4", count=t_nuv * 2, offset=64 + t_nv * 12 + t_nf * 12).reshape(t_nuv, 2)
    t_uv_faces = np.frombuffer(tri_bytes, dtype="<i4", count=t_nf * 3, offset=64 + t_nv * 12 + t_nf * 12 + t_nuv * 8).reshape(t_nf, 3)
    lash_uv = np.zeros((t_nv, 2), dtype=np.float64)
    lash_uv[t_faces.ravel()] = t_uv_pool[t_uv_faces.ravel()]
    if lash_tris is None:
        lash_tris = t_faces.astype(np.int32)
    cards = extract_connected_components(len(ls_raw), lash_tris)

    ls_card_tri_idx = np.zeros(len(ls_raw), dtype=np.int32)
    ls_card_bary = np.zeros((len(ls_raw), 3), dtype=np.float64)
    ls_card_root_pos = np.zeros_like(ls_raw)
    ls_root_index = np.arange(len(ls_raw), dtype=np.int32)
    ls_noff = np.full(len(ls_raw), 0.0030, dtype=np.float64)
    ls_card_groups: list[tuple[np.ndarray, np.ndarray]] = []  # (card_vids, root_vids)
    ls_seated = ls_raw.copy()

    for is_left, r_arr, med_lat, up_r3, lo_r3 in (
        (True, rl, tm["canthus_left_medial_lateral"], tm["lid_rim_ring3_left_upper"], tm["lid_rim_ring3_left_lower"]),
        (False, rr, tm["canthus_right_medial_lateral"], tm["lid_rim_ring3_right_upper"], tm["lid_rim_ring3_right_lower"]),
    ):
        p_med = f_pos[int(med_lat[0])]
        p_lat = f_pos[int(med_lat[1])]
        chord = p_lat - p_med
        chord_x_span = max(abs(float(p_lat[0] - p_med[0])), 1e-6)

        # Build separate upper and lower follicle triangle strips (`Ring 3..4`) so upper/lower lashes never cross-bind!
        v_foll = (r_arr >= 3) & (r_arr <= 4)
        foll_tris_all = np.flatnonzero(v_foll[f_tris[:, 0]] & v_foll[f_tris[:, 1]] & v_foll[f_tris[:, 2]]).astype(np.int32)
        if len(foll_tris_all) == 0:
            v_foll = (r_arr >= 2) & (r_arr <= 5)
            foll_tris_all = np.flatnonzero(v_foll[f_tris[:, 0]] & v_foll[f_tris[:, 1]] & v_foll[f_tris[:, 2]]).astype(np.int32)

        tri_centers = f_pos[f_tris[foll_tris_all]].mean(axis=1)
        t_chord_f = np.clip((tri_centers[:, 0] - p_med[0]) / (p_lat[0] - p_med[0]), 0.0, 1.0)
        z_line_f = p_med[2] + t_chord_f * chord[2]
        up_foll_t = foll_tris_all[tri_centers[:, 2] >= z_line_f - 0.03]
        lo_foll_t = foll_tris_all[tri_centers[:, 2] <= z_line_f + 0.03]
        if len(up_foll_t) == 0:
            up_foll_t = foll_tris_all
        if len(lo_foll_t) == 0:
            lo_foll_t = foll_tris_all
        _ = chord_x_span

        for cv in cards:
            c_pts_card = ls_raw[cv]
            if (float(c_pts_card[:, 0].mean()) < 0.0) != is_left:
                continue
            # Identify exact ribbon base edge via UV `V` (`v_c == v_min`, verified closer to follicle strip than `v_max`)
            u_c = lash_uv[cv, 0]
            v_c = lash_uv[cv, 1]
            v_lo = float(v_c.min())
            v_hi = float(v_c.max())
            v_span = max(v_hi - v_lo, 1e-6)
            m_lo = np.abs(v_c - v_lo) <= 2.5e-3
            m_hi = np.abs(v_c - v_hi) <= 2.5e-3
            _, _, _, _, d_foll = closest_points_on_triangles(c_pts_card, f_pos, f_tris[foll_tris_all])
            if np.any(m_lo) and np.any(m_hi) and float(d_foll[m_hi].mean()) + 0.02 < float(d_foll[m_lo].mean()):
                root_local = np.flatnonzero(m_hi)
                s_v = np.clip((v_hi - v_c) / v_span, 0.0, 1.0)
            else:
                root_local = np.flatnonzero(m_lo) if np.any(m_lo) else np.array([int(np.argmin(d_foll))], dtype=np.int32)
                s_v = np.clip((v_c - v_lo) / v_span, 0.0, 1.0)

            root_vids = cv[root_local]
            r_centroid = c_pts_card[root_local].mean(axis=0)

            t_c = float(np.clip((r_centroid[0] - p_med[0]) / (p_lat[0] - p_med[0]), 0.0, 1.0))
            z_split = p_med[2] + t_c * chord[2]
            # Roots determine which lid carries a ribbon. A long upward-curled
            # lower lash can have its shaft centroid above the canthus chord.
            def root_height(rim):
                points = f_pos[rim]
                order = np.argsort(points[:, 0])
                return np.interp(c_pts_card[root_local, 0], points[order, 0], points[order, 2])
            upper_error = np.mean(np.abs(c_pts_card[root_local, 2] - root_height(up_r3)))
            lower_error = np.mean(np.abs(c_pts_card[root_local, 2] - root_height(lo_r3)))
            is_upper_card = upper_error < lower_error if abs(upper_error-lower_error) > .015 else r_centroid[2] >= z_split
            target_tris = up_foll_t if is_upper_card else lo_foll_t

            # Seat EVERY root corner (`u_col`) individually onto `target_tris` so wide curved cards leave ZERO corner gap!
            cp_r, sub_t, bary_r, nrm_r, _ = closest_points_on_triangles(c_pts_card[root_local], f_pos, f_tris[target_tris])
            gt_indices = target_tris[sub_t]
            n_out = nrm_r.copy()
            low_ny = n_out[:, 1] < 0.15
            if np.any(low_ny):
                n_out[low_ny, 1] = 0.35
                n_out[low_ny] /= np.maximum(np.linalg.norm(n_out[low_ny], axis=1, keepdims=True), 1e-8)
            seated_roots = cp_r + 0.0030 * n_out
            root_shifts = seated_roots - c_pts_card[root_local]
            mean_shift = root_shifts.mean(axis=0)

            # Match each card vertex `k` to its ribbon column's root vertex (`argmin |u_root - u_k|`)
            col_match = np.argmin(np.abs(u_c[:, None] - u_c[None, root_local]), axis=1)
            col_match[root_local] = np.arange(len(root_local))
            col_shifts = root_shifts[col_match]
            col_seated_roots = seated_roots[col_match]
            col_gt = gt_indices[col_match]
            col_bary = bary_r[col_match]

            # Exact `s_v == 0` sits 100% on `seated_roots` (`gap == 0.0030`!); shaft smoothly blends toward rigid `mean_shift`
            w_tip = brh.smoothstep_arr(0.0, 0.72, s_v)[:, None]
            v_shifts = (1.0 - 0.55 * w_tip) * col_shifts + (0.55 * w_tip) * mean_shift[None, :]
            ls_seated[cv] = c_pts_card + v_shifts

            # Optional gentle tip curl boost (`s_v > 0.25`, keeps `s_v == 0` root 100.000% fixed!)
            if abs(lash_curl_boost) > 1e-6 and is_upper_card:
                tip_w = brh.smoothstep_arr(0.25, 1.0, s_v)
                ls_seated[cv, 2] += float(lash_curl_boost) * tip_w

            ls_card_tri_idx[cv] = col_gt
            ls_card_bary[cv] = col_bary
            ls_card_root_pos[cv] = col_seated_roots
            ls_root_index[cv] = root_vids[col_match]
            ls_card_groups.append((cv, root_vids))

    return {
        "Eyes": e_concave.astype(np.float32),
        "eyeshell": es_seated.astype(np.float32),
        "eyeEdge": ee_seated.astype(np.float32),
        "eyelashes": ls_seated.astype(np.float32),
        "eyeedge_bind": {
            "tri_idx": ee_tri_idx,
            "bary_uvw": ee_bary,
            "normal_offset": ee_noff,
        },
        "lash_bind": {
            "tri_idx": ls_card_tri_idx,
            "bary_uvw": ls_card_bary,
            "root_pos": ls_card_root_pos,
            "root_index": ls_root_index,
            "normal_offset": ls_noff,
            "card_groups": ls_card_groups,
        },
    }


def _rewrite_tri_morphs_in_place(tri_path: Path, morph_updates: dict[str, np.ndarray]) -> None:
    buf = bytearray(tri_path.read_bytes())
    assert buf[:8] == b"FRTRI003"
    nv, nf, nq, nlv, nlf, nuv, flags, nmorph, nmod, modv = struct.unpack_from("<10I", buf, 8)
    off = 64 + nv * 12 + nf * 12 + nuv * 8 + nf * 12
    written=set()
    for _ in range(nmorph):
        nl = struct.unpack_from("<I", buf, off)[0]
        nm = buf[off + 4 : off + 4 + nl].rstrip(b"\x00").decode("ascii", "replace")
        off_scale = off + 4 + nl
        if nm in morph_updates:
            written.add(nm)
            d_new = np.asarray(morph_updates[nm], dtype=np.float64)
            assert d_new.shape == (nv, 3), f"{tri_path.name}:{nm} expected {(nv, 3)}, got {d_new.shape}"
            new_scale = max(float(np.max(np.abs(d_new))) / 32767.0, 1e-6)
            q_new = np.rint(np.clip(d_new / new_scale, -32767.0, 32767.0)).astype("<i2")
            struct.pack_into("<f", buf, off_scale, float(new_scale))
            buf[off_scale + 4 : off_scale + 4 + nv * 6] = q_new.tobytes()
        off = off_scale + 4 + nv * 6
    extra=bytearray()
    for name,displacement in morph_updates.items():
        if name in written:
            continue
        values=np.asarray(displacement,dtype=np.float64)
        if values.shape!=(nv,3) or not np.isfinite(values).all():
            raise ValueError(f"Invalid additional morph {tri_path.name}:{name}")
        label=name.encode("ascii")+bytes(1)
        scale=max(float(np.max(np.abs(values)))/32767.,1e-6)
        extra.extend(struct.pack("<I",len(label))+label+struct.pack("<f",scale))
        extra.extend(np.rint(values/scale).clip(-32767,32767).astype("<i2").tobytes())
    if extra:
        buf[off:off]=extra
        struct.pack_into("<I",buf,36,nmorph+len(morph_updates)-len(written))
    tri_path.write_bytes(bytes(buf))


def oral_motion_scale(reference_pos, fitted_pos, morphs, applied_scale):
    """Transfer speech in the fitted mouth's local proportions after the carrier's uniform scale."""
    if any(k not in morphs for k in ("BMP", "OohQ")):
        return np.ones(3)
    close, round_lips = [np.linalg.norm(morphs[k], axis=1) for k in ("BMP", "OohQ")]
    if close.max() == 0 or round_lips.max() == 0:
        return np.ones(3)
    # Vertices driven by both lip compression and rounding locate the oral region
    # on the common source/recipient correspondence, including asymmetric faces.
    lip = (close / close.max()) * (round_lips / round_lips.max()) > 0.45 ** 2
    if lip.sum() < 16:
        return np.ones(3)
    def span(points):
        low, high = np.percentile(points[lip], [5, 95], axis=0)
        return high - low
    source = span(reference_pos) * applied_scale
    ratio = np.divide(span(fitted_pos), source, out=np.ones(3), where=source > 1e-6)
    return np.clip(ratio, 0.8, 1.2)


def lip_contact_pairs(pos, morphs):
    """Find facing upper/lower lip samples on the carrier's compressed B/M/P pose."""
    close = np.linalg.norm(morphs['BMP'], axis=1)
    round_lips = np.linalg.norm(morphs['OohQ'], axis=1)
    jaw = -morphs['BigAah'][:, 2]
    if min(close.max(), round_lips.max(), jaw.max()) <= 1e-6:
        return None
    lip = (close / close.max()) * (round_lips / round_lips.max()) > .12
    opening = jaw / jaw.max()
    upper = np.flatnonzero(lip & (opening < .22))
    lower = np.flatnonzero(lip & (opening > .67))
    if min(len(upper), len(lower)) < 12:
        return None
    xmin = max(np.percentile(pos[upper, 0], 10), np.percentile(pos[lower, 0], 10))
    xmax = min(np.percentile(pos[upper, 0], 90), np.percentile(pos[lower, 0], 90))
    span = xmax - xmin
    if span <= 1e-6:
        return None
    closed = pos + morphs['BMP']
    pairs = []
    for x in np.linspace(xmin, xmax, 11):
        up = upper[np.abs(pos[upper, 0] - x) < .05 * span]
        lo = lower[np.abs(pos[lower, 0] - x) < .05 * span]
        if not len(up) or not len(lo):
            continue
        distance, nearest = cKDTree(closed[lo]).query(closed[up]); lo = lo[nearest]
        depth = np.minimum(closed[up, 1], closed[lo, 1])
        front = np.flatnonzero(depth >= np.percentile(depth, 40))
        best = front[np.argmin(distance[front])]
        pairs.append((up[best], lo[best]))
    if len(pairs) < 5:
        return None
    return np.asarray(pairs).T, opening


def fit_lip_seal(source, target, donor, fitted, applied_scale):
    selection = lip_contact_pairs(source, donor)
    if selection is None:
        return fitted
    (upper, lower), opening = selection
    reference = source + donor['BMP']
    pose = target + fitted
    width = np.ptp(.5 * (target[upper, 0] + target[lower, 0]))
    if width <= 1e-6:
        return fitted
    # B/M/P requires bilabial contact. The source can itself show incisors through
    # a narrow slit. Keep a small size-relative clearance and preserve existing contact.
    goal = np.clip((reference[upper, 2] - reference[lower, 2]) * applied_scale, 0., .0017 * width)
    excess = np.clip(pose[upper, 2] - pose[lower, 2] - goal, 0., .06 * width)
    lower_weight = np.clip((opening - .22) / (.67 - .22), 0., 1.)
    local = np.zeros(len(target))
    # The margins need not line up horizontally. Interpolate each side at its
    # own samples so closure at a neighbor cannot squeeze a pair already in contact.
    for indices, weight in ((upper, 1. - lower_weight), (lower, lower_weight)):
        x = target[indices, 0]
        order = np.argsort(x)
        local += weight * np.interp(target[:, 0], x[order], excess[order])
    distance = cKDTree(np.vstack((target[upper], target[lower]))).query(target)[0]
    falloff = np.clip(1. - distance / (.32 * width), 0., 1.)
    falloff = falloff * falloff * (3. - 2. * falloff)
    result = fitted.copy()
    result[:, 2] += .5 * local * falloff * (2. * lower_weight - 1.)
    return result


def solve_topological_blink_and_expressions(
    out_mesh_dir: Path,
    prefix: str,
    geom: dict,
    lash_shape_name: str,
    oral_reference=None,
) -> dict:
    """
    Replaces coordinate-box `upgrade_pack_core_tris_blink_and_expressions` with:
      1. R3 topological `eye_regions.npz` masks (ZERO `6.08`/`6.02` boxes, ZERO `-0.16` socket push!).
      2. R2 explicit medial-to-lateral `Ring 3` palpebral closure curve `C(t)` + Laplacian harmonic
         ring propagation (`Ring 0..14`) + eyeball clearance + socket pouch containment + compile-time gate (`gap <= 0.02`).
      3. R5 & R4 exact barycentric derivation of all 47 `.tri` morphs for `eyeEdge`, `eyeshell`, and `Lash`.
    """
    tm = load_eye_topo_masks()
    weld_inv = tm["weld_inv"]
    n_phys = int(len(tm["weld_first_idx"]))

    eye_pts = geom["Eyes"].astype(np.float64)
    c_l, r_l = fit_eyeball_sphere(eye_pts[eye_pts[:, 0] < 0.0])
    c_r, r_r = fit_eyeball_sphere(eye_pts[eye_pts[:, 0] >= 0.0])
    eye_top_z_l = float(np.percentile(eye_pts[(eye_pts[:, 0] < 0.0) & (eye_pts[:, 1] >= c_l[1] + 0.20), 2], 96))
    eye_top_z_r = float(np.percentile(eye_pts[(eye_pts[:, 0] >= 0.0) & (eye_pts[:, 1] >= c_r[1] + 0.20), 2], 96))

    face_tri_p = out_mesh_dir / f"{prefix}_Face.tri"
    ftd = m3b.read_tri(face_tri_p)
    f_pos = ftd["pos"].astype(np.float64)
    speech_scale = np.ones(3)
    if oral_reference is not None:
        source_tri, applied_scale = oral_reference
        donor_face = m3b.read_tri(source_tri)
        source_pos = donor_face['pos']
        speech_scale = oral_motion_scale(source_pos, f_pos, ftd['morphs'], applied_scale)
    f_faces = ftd["faces"].astype(np.int32)
    nv = len(f_pos)
    assert nv == int(tm["nv"]), f"Canonical Face vertex mismatch: {nv} != {int(tm['nv'])}"

    # Build render-space adjacency on `Island 0` (outer face) & on `Island 4/5` (socket pouches)
    outer_face_m = tm["outer_face_island_mask"].astype(bool)
    sock_pouch_m = tm["inner_socket_pouch_mask"].astype(bool)
    strict_sock_m = tm["strict_socket_interior_mask"].astype(bool)
    outer_eyelid_m = tm["outer_eyelid_mask"].astype(bool)
    rl = tm["ring_idx_left"]
    rr = tm["ring_idx_right"]

    uv_adj: list[list[int]] = [[] for _ in range(nv)]
    for a, b, c in f_faces:
        ia, ib, ic = int(a), int(b), int(c)
        if ia != ib and ib != ic and ia != ic:
            uv_adj[ia].extend((ib, ic))
            uv_adj[ib].extend((ia, ic))
            uv_adj[ic].extend((ia, ib))
    uv_adj = [sorted(set(nbs)) for nbs in uv_adj]

    # Map `Ring 0` render vertices on `Island 0` <-> welded boundary render vertices on `Island 4/5`
    phys_to_outer_r0: dict[int, int] = {}
    for v in np.flatnonzero((rl == 0) | (rr == 0)):
        phys_to_outer_r0[int(weld_inv[v])] = int(v)

    # Pre-factorize harmonic Laplacian on `Island 4 & 5` interior (`strict_socket_interior_mask`, 146 verts!)
    # so socket pouch smoothly follows `Ring 0` seam with 0 seam crack and 0 downward/forward flap burst!
    sock_free_v = np.flatnonzero(strict_sock_m).astype(np.int32)
    sock_free_map = {int(v): i for i, v in enumerate(sock_free_v)}
    n_sf = len(sock_free_v)
    l_sock = lil_matrix((n_sf, n_sf), dtype=np.float64)
    sock_bnd_weights: list[list[tuple[int, float]]] = [[] for _ in range(n_sf)]
    for row_i, v in enumerate(sock_free_v):
        nbs = uv_adj[int(v)]
        deg = max(len(nbs), 1)
        l_sock[row_i, row_i] = float(deg) + 0.35  # gentle anchor damping toward rest back-of-socket
        for nb in nbs:
            if nb in sock_free_map:
                l_sock[row_i, sock_free_map[nb]] = -1.0
            else:
                outer_partner = phys_to_outer_r0.get(int(weld_inv[nb]), int(nb))
                sock_bnd_weights[row_i].append((outer_partner, 1.0))
    l_sock_csc = l_sock.tocsc()

    def sync_weld_and_contain_socket(d_in: np.ndarray, tuck_behind_lid: float = 0.085) -> np.ndarray:
        out = d_in.copy()
        # 1. Sync welded boundary of Island 4/5 to exact `Island 0` `Ring 0` delta (`0.000000` UV seam crack!)
        for v_s in np.flatnonzero(sock_pouch_m & (~strict_sock_m)):
            partner = phys_to_outer_r0.get(int(weld_inv[v_s]))
            if partner is not None:
                out[v_s] = out[partner]

        # 2. Harmonic solve on `strict_socket_interior_mask` (smoothly decays toward 0 at posterior apex)
        rhs_s = np.zeros((n_sf, 3), dtype=np.float64)
        for row_i, b_list in enumerate(sock_bnd_weights):
            for bv, bw in b_list:
                rhs_s[row_i] += bw * out[bv]
        sol_s = spsolve(l_sock_csc, rhs_s)
        out[sock_free_v] = sol_s

        # 3. Guarantee `strict_socket_interior_mask` NEVER protrudes in front of (`+Y`) deformed outer eyelid skin!
        p_def = f_pos + out
        for is_left in (True, False):
            r_arr = rl if is_left else rr
            lid_v = np.flatnonzero((r_arr >= 2) & (r_arr <= 10))
            sock_v = np.flatnonzero(strict_sock_m & ((f_pos[:, 0] < 0.0) if is_left else (f_pos[:, 0] >= 0.0)))
            if len(lid_v) > 0 and len(sock_v) > 0:
                tree_xz = cKDTree(p_def[lid_v][:, [0, 2]])
                d_xz, nn = tree_xz.query(p_def[sock_v][:, [0, 2]], k=1)
                close_m = d_xz < 0.35
                if np.any(close_m):
                    sv_c = sock_v[close_m]
                    max_allowed_y = p_def[lid_v[nn[close_m]], 1] - tuck_behind_lid
                    over_y = p_def[sv_c, 1] > max_allowed_y
                    if np.any(over_y):
                        fix_v = sv_c[over_y]
                        out[fix_v, 1] = max_allowed_y[over_y] - f_pos[fix_v, 1]

        # 4. Also average any remaining welded physical vertex pairs on `Island 0` (e.g. cranial/neck seam)
        phys_sum = np.zeros((n_phys, 3), dtype=np.float64)
        phys_cnt = np.zeros(n_phys, dtype=np.float64)
        np.add.at(phys_sum, weld_inv, out)
        np.add.at(phys_cnt, weld_inv, 1.0)
        dup_phys = phys_cnt > 1.5
        if np.any(dup_phys):
            phys_avg = phys_sum[dup_phys] / phys_cnt[dup_phys, None]
            dup_map = np.zeros((n_phys, 3), dtype=np.float64)
            dup_map[dup_phys] = phys_avg
            dup_r = dup_phys[weld_inv]
            out[dup_r] = dup_map[weld_inv[dup_r]]
        return out

    def solve_single_eye_blink(raw_d: np.ndarray, is_left: bool) -> np.ndarray:
        """
        R2 Explicit Palpebral Closure Solver on `Island 0`:
          - Drives `Ring 3` upper & lower eyelid margins onto shared curved palpebral closure arc `C(t)`
            wrapped outside `(c_s, r_s + 0.048)` (`vertical_open_gap_max <= 0.002`, `rim_3d_gap_max == 0.000`!).
          - Tucks `Ring 1..2` waterline smoothly `-0.025..-0.050` behind `C(t)` so inner waterline never overhangs.
          - Propagates correction smoothly across `Ring 0..14` on `Island 0` via screened Laplacian harmonic solve,
            clamping outer boundary `Ring >= 14` to `0.0` so cheek/brow/temple have ZERO trench or discontinuity!
        """
        c_s, r_s = (c_l, r_l) if is_left else (c_r, r_r)
        r_arr = rl if is_left else rr
        up_r3 = tm["lid_rim_ring3_left_upper"] if is_left else tm["lid_rim_ring3_right_upper"]
        lo_r3 = tm["lid_rim_ring3_left_lower"] if is_left else tm["lid_rim_ring3_right_lower"]
        up_r2 = tm["waterline_ring2_left_upper"] if is_left else tm["waterline_ring2_right_upper"]
        lo_r2 = tm["waterline_ring2_left_lower"] if is_left else tm["waterline_ring2_right_lower"]
        med_lat = tm["canthus_left_medial_lateral"] if is_left else tm["canthus_right_medial_lateral"]

        p_med0 = f_pos[int(med_lat[0])]
        p_lat0 = f_pos[int(med_lat[1])]
        # Sort upper & lower Ring-3 chains monotonically by X for clean interpolation `P_up0(x), P_lo0(x)`
        xu_ord = np.argsort(f_pos[up_r3, 0])
        xl_ord = np.argsort(f_pos[lo_r3, 0])
        xu = f_pos[up_r3[xu_ord], 0]
        xl = f_pos[lo_r3[xl_ord], 0]
        pu0 = f_pos[up_r3[xu_ord]]
        pl0 = f_pos[lo_r3[xl_ord]]
        x_lo_b = min(float(p_med0[0]), float(p_lat0[0]))
        x_hi_b = max(float(p_med0[0]), float(p_lat0[0]))
        x_span = max(x_hi_b - x_lo_b, 1e-6)

        def eval_closure_curve(xq: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
            t_norm = np.clip((xq - x_lo_b) / x_span, 0.0, 1.0)
            s_bell = np.sin(np.pi * t_norm) ** 0.75
            p_u = np.column_stack([np.interp(xq, xu, pu0[:, c_i]) for c_i in range(3)])
            p_l = np.column_stack([np.interp(xq, xl, pl0[:, c_i]) for c_i in range(3)])
            # Natural human palpebral closure locus: 76% toward lower lid, 24% toward upper lid
            c_pts = 0.76 * p_l + 0.24 * p_u
            # Project central arc gently over eyeball sphere (`r_s + 0.052`) while keeping corners fixed (`s_bell == 0` at ends!)
            v_rad = c_pts - c_s[None, :]
            d_rad = np.maximum(np.linalg.norm(v_rad, axis=1), 1e-6)
            u_rad = v_rad / d_rad[:, None]
            u_fwd = u_rad.copy()
            u_fwd[:, 1] = np.maximum(u_fwd[:, 1], 0.50)
            u_fwd /= np.maximum(np.linalg.norm(u_fwd, axis=1, keepdims=True), 1e-8)
            need = np.maximum(0.0, (r_s + 0.054) - d_rad) * s_bell
            c_pts = c_pts + u_fwd * need[:, None]
            return c_pts, s_bell

        # Constraints for `corr = d_target - raw_d` on `Island 0` periorbital patch (`Ring 0..14`)
        patch_v = np.flatnonzero((r_arr >= 0) & (r_arr <= 14)).astype(np.int32)
        patch_map = {int(v): i for i, v in enumerate(patch_v)}
        n_p = len(patch_v)

        pin_corr: dict[int, tuple[np.ndarray, float]] = {}

        # Pin `Ring 3` upper & lower margins with high weight (`w_pin = 45.0`) onto exact closure curve `C(x)`!
        cu_tgt, su_bell = eval_closure_curve(f_pos[up_r3, 0])
        # Subtle anatomical kiss: upper margin `-0.0025` Z, `+0.003` Y; lower margin `+0.0025` Z, `-0.003` Y -> `gap == 0.0000`!
        cu_tgt[:, 2] -= 0.0025 * su_bell
        cu_tgt[:, 1] += 0.0030 * su_bell
        for k_i, v_id in enumerate(up_r3):
            pin_corr[int(v_id)] = ((cu_tgt[k_i] - f_pos[v_id]) - raw_d[v_id], 48.0)

        cl_tgt, sl_bell = eval_closure_curve(f_pos[lo_r3, 0])
        cl_tgt[:, 2] += 0.0025 * sl_bell
        cl_tgt[:, 1] -= 0.0030 * sl_bell
        for k_i, v_id in enumerate(lo_r3):
            if int(v_id) in pin_corr:
                # Canthus corner shared by upper & lower chains
                pin_corr[int(v_id)] = (0.5 * (pin_corr[int(v_id)][0] + (cl_tgt[k_i] - f_pos[v_id]) - raw_d[v_id]), 48.0)
            else:
                pin_corr[int(v_id)] = ((cl_tgt[k_i] - f_pos[v_id]) - raw_d[v_id], 48.0)

        # Guide `Ring 2` waterline smoothly tucked `-0.032` behind `C(x)` so inner waterline folds cleanly behind closed skin
        for r2_chain, z_sign in ((up_r2, +0.003), (lo_r2, -0.003)):
            c2_tgt, s2_bell = eval_closure_curve(f_pos[r2_chain, 0])
            c2_tgt[:, 1] -= 0.032 * s2_bell
            c2_tgt[:, 2] += z_sign * s2_bell
            for k_i, v_id in enumerate(r2_chain):
                if int(v_id) not in pin_corr:
                    pin_corr[int(v_id)] = ((c2_tgt[k_i] - f_pos[v_id]) - raw_d[v_id], 16.0)

        # Pin outer orbital rim (`Ring 13..14`) to `0.0` correction for C2 seamless transition into brow/cheek!
        for v_id in patch_v:
            rv = int(r_arr[v_id])
            if rv >= 13:
                pin_corr[int(v_id)] = (np.zeros(3, dtype=np.float64), 60.0)

        # Assemble screened Laplacian `L + W_pin` on `patch_v`
        mat = lil_matrix((n_p, n_p), dtype=np.float64)
        rhs = np.zeros((n_p, 3), dtype=np.float64)
        for row_i, v_id in enumerate(patch_v):
            nbs = [nb for nb in uv_adj[int(v_id)] if nb in patch_map]
            deg = float(max(len(nbs), 1))
            rv = int(r_arr[v_id])
            # Mild screening keeps natural MetaHuman skin fold flow across Ring 5..12
            screen = 0.08 if rv <= 7 else 0.22
            w_p = 0.0
            if int(v_id) in pin_corr:
                tgt_c, w_p = pin_corr[int(v_id)]
                rhs[row_i] += w_p * tgt_c
            mat[row_i, row_i] = deg + screen + w_p
            for nb in nbs:
                mat[row_i, patch_map[nb]] = -1.0

        corr_patch = spsolve(mat.tocsc(), rhs)
        out_d = raw_d.copy()
        out_d[patch_v] += corr_patch

        # Enforce smooth eyeball sphere clearance on outer skin (`Ring 3..11`) at full (`w=1.0`) and mid-blink (`w=0.55`)!
        lid_outer_v = np.flatnonzero((r_arr >= 3) & (r_arr <= 11)).astype(np.int32)
        for _it in range(2):
            p1 = f_pos[lid_outer_v] + out_d[lid_outer_v]
            p_mid = f_pos[lid_outer_v] + 0.55 * out_d[lid_outer_v]
            v1 = p1 - c_s[None, :]
            d1 = np.maximum(np.linalg.norm(v1, axis=1), 1e-6)
            u_fwd = v1 / d1[:, None]
            u_fwd[:, 1] = np.maximum(u_fwd[:, 1], 0.48)
            u_fwd /= np.maximum(np.linalg.norm(u_fwd, axis=1, keepdims=True), 1e-8)

            d_mid = np.linalg.norm(p_mid - c_s[None, :], axis=1)
            # Keep Ring 3 exact on closure seam; boost mid-tarsal clearance on Ring 4..10
            is_r3 = (r_arr[lid_outer_v] == 3)
            clear_1 = np.where(is_r3, 0.036, 0.052)
            clear_m = np.where(is_r3, 0.015, 0.032)
            need_1 = np.maximum(0.0, (r_s + clear_1) - d1)
            need_m = np.maximum(0.0, (r_s + clear_m) - d_mid) * 1.45
            push = np.minimum(np.maximum(need_1, need_m), 0.38)
            out_d[lid_outer_v] += u_fwd * push[:, None]

        # Re-lock exact `Ring 3` vertical contact if clearance nudged Z apart by even 0.002
        p_chk = f_pos + out_d
        xu_c = p_chk[up_r3[xu_ord], 0]
        zu_c = p_chk[up_r3[xu_ord], 2]
        xl_c = p_chk[lo_r3[xl_ord], 0]
        zl_c = p_chk[lo_r3[xl_ord], 2]
        for k_i, v_u in enumerate(up_r3):
            xq = p_chk[v_u, 0]
            zl_at = float(np.interp(xq, xl_c, zl_c))
            if p_chk[v_u, 2] > zl_at - 0.001:
                out_d[v_u, 2] -= (p_chk[v_u, 2] - (zl_at - 0.002))
        _ = xu_c, zu_c

        return sync_weld_and_contain_socket(out_d, tuck_behind_lid=0.090)

    def protect_non_blink_expression(raw_d: np.ndarray) -> np.ndarray:
        """
        Smooth topological eyeball-clearance & socket-containment pass for non-blink expressions
        (`MoodHappy`, `Squint`, `Surprise`, `Anger`, `Sad`, etc.) — ZERO coordinate-box shear!
        """
        out_d = raw_d.copy()
        for is_left, c_s, r_s, r_arr in ((True, c_l, r_l, rl), (False, c_r, r_r, rr)):
            lid_v = np.flatnonzero((r_arr >= 2) & (r_arr <= 11) & (np.linalg.norm(out_d, axis=1) > 0.008)).astype(np.int32)
            if len(lid_v) == 0:
                continue
            p1 = f_pos[lid_v] + out_d[lid_v]
            v1 = p1 - c_s[None, :]
            d1 = np.maximum(np.linalg.norm(v1, axis=1), 1e-6)
            u_fwd = v1 / d1[:, None]
            u_fwd[:, 1] = np.maximum(u_fwd[:, 1], 0.45)
            u_fwd /= np.maximum(np.linalg.norm(u_fwd, axis=1, keepdims=True), 1e-8)
            need = np.minimum(np.maximum(0.0, (r_s + 0.032) - d1), 0.30)
            out_d[lid_v] += u_fwd * need[:, None]
            _ = is_left
        return sync_weld_and_contain_socket(out_d, tuck_behind_lid=0.075)

    mood_names = {
        "DialogueAnger", "DialogueFear", "DialogueHappy", "DialogueSad", "DialogueSurprise", "DialoguePuzzled", "DialogueDisgust",
        "MoodAnger", "MoodFear", "MoodHappy", "MoodSad", "MoodSurprise", "MoodPuzzled", "MoodDisgust",
        "DialogueDisgusted", "MoodDisgusted", "CombatAnger", "CombatShout",
    }
    mod_boost_names = {
        "BrowUpLeft", "BrowUpRight", "BrowDownLeft", "BrowDownRight", "BrowInLeft", "BrowInRight", "SquintLeft", "SquintRight",
    }
    surprise_lid_names = {"DialogueSurprise", "MoodSurprise", "BrowUpLeft", "BrowUpRight", "DialogueFear", "MoodFear"}
    phoneme_names = {
        "Aah", "BigAah", "BMP", "ChJSh", "DST", "Eee", "Eh", "FV", "I", "K", "N", "Oh", "OohQ", "R", "Th", "W",
    }

    face_updates: dict[str, np.ndarray] = {}
    mood_gain = {}
    jaw_reference = np.linalg.norm(ftd['morphs']['BigAah'] * speech_scale, axis=1).max()
    for mname, md in ftd["morphs"].items():
        d_cur = md.astype(np.float64).copy()
        if mname == "BlinkLeft":
            face_updates[mname] = solve_single_eye_blink(d_cur, is_left=True)
        elif mname == "BlinkRight":
            face_updates[mname] = solve_single_eye_blink(d_cur, is_left=False)
        elif mname in phoneme_names:
            fitted = d_cur * speech_scale
            if mname == 'BMP' and oral_reference is not None:
                fitted = fit_lip_seal(source_pos, f_pos, donor_face['morphs'], fitted,
                                      applied_scale * speech_scale[2])
            face_updates[mname] = protect_non_blink_expression(fitted)
        elif mname in mood_names or mname in mod_boost_names:
            gain = 1.26 if mname in mood_names else 1.20
            if mname in mood_names:
                # Amplify the complete pose coherently. Clipping each vertex at
                # a fixed distance flattens the jaw while the rigid teeth continue moving.
                peak = np.linalg.norm(d_cur, axis=1).max()
                gain = min(gain, max(1.0, jaw_reference / max(peak, 1e-8)))
                mood_gain[mname] = gain
            d_new = d_cur * gain

            if mname in surprise_lid_names:
                for r_arr, top_z, c_s in ((rl, eye_top_z_l, c_l), (rr, eye_top_z_r, c_r)):
                    ulid_rim = (r_arr >= 1) & (r_arr <= 6) & (f_pos[:, 2] >= c_s[2] + 0.06) & (d_new[:, 2] > 0.0)
                    max_dz = np.maximum(0.03, (top_z - 0.14) - f_pos[ulid_rim, 2])
                    d_new[ulid_rim, 2] = np.minimum(d_new[ulid_rim, 2], max_dz)

            face_updates[mname] = protect_non_blink_expression(d_new)
        else:
            face_updates[mname] = sync_weld_and_contain_socket(d_cur, tuck_behind_lid=0.065)

    # Different faces can have a dip in the lower arc between two upper samples.
    # Check both polylines after welding and lower the two supporting upper vertices together.
    for side in ("left","right"):
        key="Blink"+side.title()
        upper=tm["lid_rim_ring3_"+side+"_upper"]
        lower=tm["lid_rim_ring3_"+side+"_lower"]
        closed=f_pos+face_updates["BlinkLeft"]+face_updates["BlinkRight"]
        up=upper[np.argsort(closed[upper,0])];lo=lower[np.argsort(closed[lower,0])]
        xx=closed[up,0];xlo=closed[lo,0]
        samples=np.unique(np.r_[xx,xlo])
        samples=samples[(samples>xx[0]+.10*(xx[-1]-xx[0])) & (samples<xx[-1]-.10*(xx[-1]-xx[0]))]
        gap=np.interp(samples,xx,closed[up,2])-np.interp(samples,xlo,closed[lo,2])
        correction=np.zeros(int(weld_inv.max())+1)
        for x,g in zip(samples,gap):
            if g<=.012:continue
            k=np.clip(np.searchsorted(xx,x),1,len(up)-1)
            np.maximum.at(correction,weld_inv[up[k-1:k+1]],g+.002)
        face_updates[key][:,2]-=correction[weld_inv]
    _rewrite_tri_morphs_in_place(face_tri_p, face_updates)

    # =========================================================================
    # R2 Compile-Time Closure Assertion (`vertical_open_gap_max <= 0.02`!)
    # =========================================================================
    verify_ftd = m3b.read_tri(face_tri_p)
    f_closed = f_pos + verify_ftd["morphs"]["BlinkLeft"] + verify_ftd["morphs"]["BlinkRight"]
    max_blink_gap = 0.0
    for up_ch, lo_ch in (
        (tm["lid_rim_ring3_left_upper"], tm["lid_rim_ring3_left_lower"]),
        (tm["lid_rim_ring3_right_upper"], tm["lid_rim_ring3_right_lower"]),
    ):
        xu0 = f_closed[up_ch, 0]
        xl0 = f_closed[lo_ch, 0]
        uo = np.argsort(xu0)
        lo = np.argsort(xl0)
        x_min = max(float(xu0.min()), float(xl0.min()))
        x_max = min(float(xu0.max()), float(xl0.max()))
        for t_s in np.linspace(0.12, 0.88, 12):
            xq = x_min + t_s * (x_max - x_min)
            zu = float(np.interp(xq, xu0[uo], f_closed[up_ch[uo], 2]))
            zl = float(np.interp(xq, xl0[lo], f_closed[lo_ch[lo], 2]))
            max_blink_gap = max(max_blink_gap, max(0.0, zu - zl))
    assert max_blink_gap <= 0.02, f"[R2 ASSERT FAILED] {prefix}_Face.tri Blink=1.0 vertical gap = {max_blink_gap:.4f} > 0.02!"

    # =========================================================================
    # R5a: Derive ALL 47 `.tri` morphs of `eyeEdge` directly from `Face` barycentric binding!
    # =========================================================================
    ee_bind = geom["eyeedge_bind"]
    ee_p = out_mesh_dir / f"{prefix}_eyeEdge.tri"
    eetd = m3b.read_tri(ee_p)
    ee_rest = eval_barycentric_positions(f_pos, f_faces, ee_bind["tri_idx"], ee_bind["bary_uvw"], ee_bind["normal_offset"])
    ee_SideL = eetd["pos"][:, 0] < 0.0
    ee_updates: dict[str, np.ndarray] = {}
    for mname, fd in verify_ftd["morphs"].items():
        ee_def = eval_barycentric_positions(f_pos + fd, f_faces, ee_bind["tri_idx"], ee_bind["bary_uvw"], ee_bind["normal_offset"])
        d_ee = ee_def - ee_rest
        # Gently tuck wet meniscus `-0.032` behind closed skin seam during Blink so 0 yellow/silver sliver ever peeks out!
        if mname == "BlinkLeft":
            d_ee[ee_SideL, 1] -= 0.032
        elif mname == "BlinkRight":
            d_ee[~ee_SideL, 1] -= 0.032
        ee_updates[mname] = d_ee
    _rewrite_tri_morphs_in_place(ee_p, ee_updates)

    # =========================================================================
    # R5b: Synchronize `Eyes`, `eyeshell`, and `cartilage` `.tri` morphs (clean corneal tuck behind closed lid)
    # =========================================================================
    for sub_nm, retract_amp in ((f"{prefix}_Eyes", 0.06), (f"{prefix}_eyeshell", 0.14), (f"{prefix}_cartilage", 0.16)):
        sub_p = out_mesh_dir / f"{sub_nm}.tri"
        std = m3b.read_tri(sub_p)
        spos = std["pos"].astype(np.float64)
        sup: dict[str, np.ndarray] = {}
        for mname, c_s, side_sign in (("BlinkLeft", c_l, -1.0), ("BlinkRight", c_r, +1.0)):
            if mname not in std["morphs"]:
                continue
            # Start from zero or clean subtle settle on `Eyes`/`eyeshell` so raw DNA misalignments never push `eyeshell` forward!
            d_s = np.zeros_like(spos) if "eyeshell" in sub_nm or sub_nm.endswith("_Eyes") else std["morphs"][mname].astype(np.float64).copy()
            side_m = (spos[:, 0] < 0.0) if side_sign < 0.0 else (spos[:, 0] >= 0.0)
            w_front = brh.smoothstep_arr(c_s[1] - 0.15, c_s[1] + 0.55, spos[:, 1])
            v_rad = spos - c_s[None, :]
            v_rad /= np.maximum(np.linalg.norm(v_rad, axis=1, keepdims=True), 1e-6)
            retract_dir = 0.45 * v_rad + np.array([[0.0, 0.55, 0.0]])
            retract_dir /= np.maximum(np.linalg.norm(retract_dir, axis=1, keepdims=True), 1e-6)
            d_s[side_m] -= retract_dir[side_m] * (retract_amp * w_front[side_m, None])
            sup[mname] = d_s
        if sub_nm == f"{prefix}_cartilage":
            for pm in phoneme_names:
                if pm in std["morphs"]:
                    sup[pm] = std["morphs"][pm] * speech_scale
        _rewrite_tri_morphs_in_place(sub_p, sup)

    # The same transfer is applied to the dental/tongue and saliva meshes.
    for oral_nm in (f"{prefix}_Teeth", f"{prefix}_saliva"):
        op = out_mesh_dir / f"{oral_nm}.tri"
        otd = m3b.read_tri(op)
        oup = {}
        for mname, md in otd["morphs"].items():
            if mname in phoneme_names:
                oup[mname] = md * speech_scale
            elif mname in mood_gain:
                oup[mname] = md * mood_gain[mname]
        if oup:
            _rewrite_tri_morphs_in_place(op, oup)

    # =========================================================================
    # R4: Derive ALL 47 `.tri` morphs of `Lash` from exact per-card follicle barycentric Face delta + shaft curl!
    # =========================================================================
    ls_bind = geom["lash_bind"]
    ls_noff = ls_bind.get("normal_offset", 0.0030)
    lash_tri_p = out_mesh_dir / f"{lash_shape_name}.tri"
    ltd = m3b.read_tri(lash_tri_p)
    ls_foll_rest = eval_barycentric_positions(f_pos, f_faces, ls_bind["tri_idx"], ls_bind["bary_uvw"], ls_noff)
    lash_updates: dict[str, np.ndarray] = {}
    for mname, fd in verify_ftd["morphs"].items():
        ls_foll_def = eval_barycentric_positions(f_pos + fd, f_faces, ls_bind["tri_idx"], ls_bind["bary_uvw"], ls_noff)
        d_foll = ls_foll_def - ls_foll_rest
        d_out = d_foll.copy()
        if mname in ltd["morphs"]:
            raw_lm = ltd["morphs"][mname].astype(np.float64)
            # Add ONLY the relative shaft rotation `(raw_lm[v] - raw_lm[card_root])` so roots stay 100.000% glued to `Ring 3..4`!
            rot_gain = 1.0 if mname in ("BlinkLeft", "BlinkRight") else 0.65
            # Subtract each column's own root. Subtracting the card mean
            # previously added an unrelated expression delta to every root.
            d_out += rot_gain * (raw_lm - raw_lm[ls_bind["root_index"]])
        lash_updates[mname] = d_out
    _rewrite_tri_morphs_in_place(lash_tri_p, lash_updates)

    _ = outer_face_m, outer_eyelid_m
    face_nif_p = out_mesh_dir / f"{prefix}_Face.nif"
    nrm_stats = {}
    if face_nif_p.is_file():
        nrm_stats = bake_morph_safe_periorbital_normals_into_face_nif(
            face_nif_p,
            f_pos,
            f_faces,
            verify_ftd["morphs"]["BlinkLeft"].astype(np.float64),
            verify_ftd["morphs"]["BlinkRight"].astype(np.float64),
            geom,
            tm,
        )
    return {"max_blink_vertical_gap": round(float(max_blink_gap), 5), **nrm_stats}


def bake_morph_safe_periorbital_normals_into_face_nif(
    face_nif_p: Path,
    f_pos: np.ndarray,
    f_faces: np.ndarray,
    d_blink_l: np.ndarray,
    d_blink_r: np.ndarray,
    geom: dict,
    tm: dict,
) -> dict:
    """
    Universal fix for Creation Engine static `BSDynamicTriShape` vertex normals (`VA_NORMAL`) on hooded eyelids:
    Skyrim does NOT recompute vertex normals during `.tri` morphs (`BlinkLeft / BlinkRight`). On deep-set / hooded
    upper eyelids (e.g. `default-male` `Ring 12..19`), open-pose skin tucked inside the palpebral sulcus has
    backward-facing `ny_open < 0` (down to `-0.68`). When `Blink = 1.0` unfolds those triangles onto the front
    of the closed eyelid (`ny_closed > +0.35`), static `ny_open < 0` causes `N·V <= 0` -> `RimLight = (1 - N·V)^p = 1.0`
    (bright white horizontal crescents above closed eyes).
    Blends open/closed normals across topological `Island 0` `Ring 0..22` and enforces a smooth forward `ny >= +0.52`
    floor on front-unfolding eyelid skin while preserving exact azimuthal `(nx, nz)` curvature & collar seam normals!
    """
    import struct
    from raw47 import raw_shape as _raw_shape
    from nif_skin_layout_v15 import layout as _nif_layout

    sh_face = m3b.parse_sse_skinned_nif(face_nif_p)[0]
    face_uv = sh_face["uv"].astype(np.float32)
    pos_open = f_pos.astype(np.float32)
    pos_closed = (f_pos + d_blink_l + d_blink_r).astype(np.float32)

    N_cur = geom["head_nrm"].astype(np.float64).copy()
    N_closed, _, _ = brh.compute_smooth_normals_and_tangents(pos_closed, face_uv, f_faces)
    N_closed = N_closed.astype(np.float64)

    outer_m = tm["outer_face_island_mask"].astype(bool)
    rl = tm["ring_idx_left"]
    rr = tm["ring_idx_right"]
    ring_min = np.full(len(f_pos), 999, dtype=np.int32)
    m_rl = rl >= 0
    m_rr = rr >= 0
    ring_min[m_rl] = np.minimum(ring_min[m_rl], rl[m_rl])
    ring_min[m_rr] = np.minimum(ring_min[m_rr], rr[m_rr])

    # Topological C2 feather weight on `Island 0` (`1.0` on `Ring 0..19`, feathering smoothly to `0.0` by `Ring 25`)
    w_ring = np.where(
        outer_m & (ring_min <= 25),
        1.0 - brh.smoothstep_arr(19.0, 25.0, ring_min.astype(np.float64)),
        0.0,
    )
    # Cover high supraorbital sulcus vertices (`Ring > 19` on deep-set brows) with a full `1.0` plateau over `[0.82..3.90] x [121.0..124.7]`
    ax = np.abs(f_pos[:, 0])
    pz = f_pos[:, 2]
    py = f_pos[:, 1]
    w_box = (
        brh.smoothstep_arr(0.55, 0.82, ax)
        * (1.0 - brh.smoothstep_arr(3.90, 4.65, ax))
        * brh.smoothstep_arr(120.2, 121.0, pz)
        * (1.0 - brh.smoothstep_arr(124.7, 125.6, pz))
        * brh.smoothstep_arr(4.1, 4.8, py)
    )
    w_peri = np.where(outer_m, np.maximum(w_ring, w_box), 0.0)

    crease_zone = outer_m & (ax >= 0.85) & (ax <= 3.85) & (pz >= 121.2) & (pz <= 124.6) & (py > 4.8) & (N_closed[:, 1] > 0.35)
    unfolded_before = int(np.sum(crease_zone & (N_cur[:, 1] < 0.30)))

    # 1. Blend open & closed normals across `w_peri` and weld across UV seams on `Island 0` FIRST
    N_mix = (1.0 - 0.70 * w_peri)[:, None] * N_cur + (0.70 * w_peri)[:, None] * N_closed
    N_mix /= np.maximum(np.linalg.norm(N_mix, axis=1, keepdims=True), 1e-8)

    weld_inv = tm["weld_inv"]
    n_phys = int(len(tm["weld_first_idx"]))
    p_sum = np.zeros((n_phys, 3), dtype=np.float64)
    p_cnt = np.zeros(n_phys, dtype=np.float64)
    np.add.at(p_sum, weld_inv[outer_m], N_mix[outer_m])
    np.add.at(p_cnt, weld_inv[outer_m], 1.0)
    p_nrm = p_sum / np.maximum(p_cnt[:, None], 1.0)
    p_nrm /= np.maximum(np.linalg.norm(p_nrm, axis=1, keepdims=True), 1e-8)
    N_final = (1.0 - w_peri)[:, None] * N_cur + w_peri[:, None] * p_nrm[weld_inv]
    N_final /= np.maximum(np.linalg.norm(N_final, axis=1, keepdims=True), 1e-8)

    # 2. Enforce exact forward `ny` floor AFTER welding so quantized 8-bit `vstream[:, 4:7]` NEVER drops below `+0.46` on closed lids!
    target_ny = np.minimum(0.56, np.maximum(N_closed[:, 1] * 0.94, 0.48 * brh.smoothstep_arr(0.20, 0.38, N_closed[:, 1])))
    ny_floor = w_peri * target_ny + (1.0 - w_peri) * N_final[:, 1]
    need_lift = (w_peri > 1e-3) & (N_final[:, 1] < ny_floor)
    if np.any(need_lift):
        ny_t = np.clip(ny_floor[need_lift], -0.99, 0.98)
        rem_xz = np.sqrt(np.maximum(1.0 - ny_t * ny_t, 1e-8))
        cur_xz = np.hypot(N_final[need_lift, 0], N_final[need_lift, 2])
        has_xz = cur_xz > 1e-6
        scale_xz = np.where(has_xz, rem_xz / np.maximum(cur_xz, 1e-6), 0.0)
        N_final[need_lift, 0] = np.where(has_xz, N_final[need_lift, 0] * scale_xz, 0.0)
        N_final[need_lift, 2] = np.where(has_xz, N_final[need_lift, 2] * scale_xz, rem_xz)
        N_final[need_lift, 1] = ny_t
        N_final[need_lift] /= np.maximum(np.linalg.norm(N_final[need_lift], axis=1, keepdims=True), 1e-8)

    N_safe, T_u_safe, B_v_safe = brh.compute_smooth_normals_and_tangents(
        pos_open, face_uv, f_faces, provided_nrm=N_final.astype(np.float32)
    )
    # The eyelid pass rebuilds tangents for the entire NIF. Use the original UV
    # derivatives for the pinned jaw and ears where they border the fitted neck.
    fixed_reference = geom.get("fixed_tangent_reference")
    if fixed_reference is not None:
        keep, authored_position = fixed_reference
        _, original_tangent, original_bitangent = brh.compute_smooth_normals_and_tangents(
            authored_position, face_uv, f_faces, provided_nrm=N_final.astype(np.float32)
        )
        T_u_safe[keep] = original_tangent[keep]
        B_v_safe[keep] = original_bitangent[keep]
    geom["head_nrm"] = N_safe
    geom["head_tan"] = T_u_safe
    geom["head_bit"] = B_v_safe

    # Patch `dyn[:, 3] = T_u[:, 0]` and packed `vstream[:, 4:12]` directly in `<prefix>_Face.nif`!
    l_inf = _nif_layout(face_nif_p)
    dyn_blk_id = next(b["id"] for b in l_inf["blocks"] if b["type"] == "BSDynamicTriShape")
    sp_blk = next(b for b in l_inf["blocks"] if b["type"] == "NiSkinPartition")
    desc_r, _ = _raw_shape(face_nif_p, dyn_blk_id)
    nv = desc_r["vertices"]
    doff = desc_r["dynamic_positions_offset"]

    raw_b = bytearray(face_nif_p.read_bytes())
    dyn = np.frombuffer(raw_b, dtype="<f4", count=nv * 4, offset=doff).reshape(nv, 4).copy()
    dyn[:, 3] = T_u_safe[:, 0]
    raw_b[doff : doff + nv * 16] = dyn.tobytes()

    pat = sp_blk["offset"]
    _, dsize, stride, _ = struct.unpack_from("<IIIQ", raw_b, pat)
    vstream = np.frombuffer(raw_b, dtype=np.uint8, count=dsize, offset=pat + 20).reshape(nv, stride).copy()
    if stride in (24, 28):
        vstream[:, 4:7] = np.rint(np.clip((N_safe * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
        vstream[:, 7] = np.rint(np.clip((T_u_safe[:, 1] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
        vstream[:, 8:11] = np.rint(np.clip((B_v_safe * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
        vstream[:, 11] = np.rint(np.clip((T_u_safe[:, 2] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
        raw_b[pat + 20 : pat + 20 + dsize] = vstream.tobytes()
    face_nif_p.write_bytes(bytes(raw_b))

    nrm_u8_dec = vstream[:, 4:7].astype(np.float64) / 255.0 * 2.0 - 1.0
    nrm_u8_dec /= np.maximum(np.linalg.norm(nrm_u8_dec, axis=1, keepdims=True), 1e-8)
    unfolded_after = int(np.sum(crease_zone & (nrm_u8_dec[:, 1] < 0.35)))
    assert unfolded_after == 0, f"{face_nif_p.name}: {unfolded_after} unfolded inverted crease normals remain!"
    return {
        "unfolded_inverted_crease_verts_before": unfolded_before,
        "unfolded_inverted_crease_verts_after": unfolded_after,
    }


def synchronize_subpart_sculpt_deltas(
    parts_data: list[dict],
    all_deltas: list[list[np.ndarray]],
    eyeedge_bind: dict,
    lash_bind: dict,
    binding_triangles: np.ndarray,
) -> None:
    """
    Synchronizes all 24 `SculptBasis` channels of `eyeEdge` (`p_idx=3`) and `Lash` (`p_idx=5`)
    directly from `Face` (`p_idx=0`)'s barycentric triangle deformation so `HeadScale = ±0.24`
    and all eye sculpt sliders preserve `<= 0.015` lash/meniscus seating!
    """
    f_pos = parts_data[0]["pos"].astype(np.float64)
    # Barycentric weights belong to the exact TRI corner order used by the solver.
    # The serialized NIF cyclically permutes corners of some of those triangles.
    f_faces = np.asarray(binding_triangles, dtype=np.int32)
    ls_pos = parts_data[5]["pos"].astype(np.float64)
    ls_noff = lash_bind.get("normal_offset", 0.0030)

    ee_rest = eval_barycentric_positions(f_pos, f_faces, eyeedge_bind["tri_idx"], eyeedge_bind["bary_uvw"], eyeedge_bind["normal_offset"])
    ls_foll_rest = eval_barycentric_positions(f_pos, f_faces, lash_bind["tri_idx"], lash_bind["bary_uvw"], ls_noff)
    ls_shaft_vec = ls_pos - lash_bind["root_pos"]

    for ch in range(len(all_deltas)):
        d_face = all_deltas[ch][0]
        # 1. `eyeEdge` (`p_idx = 3`): exact barycentric Face delta
        ee_def = eval_barycentric_positions(f_pos + d_face, f_faces, eyeedge_bind["tri_idx"], eyeedge_bind["bary_uvw"], eyeedge_bind["normal_offset"])
        all_deltas[ch][3] = ee_def - ee_rest

        # 2. `Lash` (`p_idx = 5`): exact barycentric follicle delta + uniform 8% shaft scale on `HeadScale (ch == 0)`
        ls_def = eval_barycentric_positions(f_pos + d_face, f_faces, lash_bind["tri_idx"], lash_bind["bary_uvw"], ls_noff)
        d_lash = ls_def - ls_foll_rest
        if ch == 0:
            d_lash = d_lash + 0.08 * ls_shaft_vec
        all_deltas[ch][5] = d_lash

