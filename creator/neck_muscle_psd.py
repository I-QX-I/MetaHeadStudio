"""Bake real-time pose-space neck muscle deformations (`NeckMusclePSD.bin` / `AGYPSD01`).

Generates 6 sparse pose-space deformation channels on the structured cervical shell:
  0: yaw_left   — contralateral right sternocleidomastoid (SCM) contraction + platysma + LBS volume preservation
  1: yaw_right  — contralateral left sternocleidomastoid (SCM) contraction + platysma + LBS volume preservation
  2: pitch_up   — anterior throat / sternohyoid / SCM elongation + suprasternal hollow definition
  3: pitch_down — soft submental compression + posterior nuchal tension
  4: roll_left  — right lateral scalene/SCM tension + left smooth fold-free compression
  5: roll_right — mirror of roll_left

Hybrid universal authoring:
  - For MetaHuman DNA inputs (`mesh-0.agymesh` present): extracts this character's own 4D-scanned
    MetaHuman neck blend targets (`neck_mastoidContract_R/L`, `head_turnLeft/Right/Up/Down_D`,
    `neck_stretch_R/L`, `neck_throatUp/Down`) and fuses them with the anatomical SCM/LBS-volume model.
  - For arbitrary third-party static OBJ inputs: synthesizes all 6 anatomical muscle channels
    anchored directly to this character's ear/mastoid landmarks and receiving body collar.
  - Strictly guarantees 0.000 displacement on cranial border (Ring 0) and body collar (Ring 14).
"""
from __future__ import annotations

from pathlib import Path
import struct
import numpy as np
from scipy.spatial import cKDTree

import metahead_compiler as dna
import build_agy_m3_neck_and_sculpt_basis as m3b
from eye_barycentric_and_blink_solver import closest_points_on_triangles


CHANNEL_NAMES = ("yaw_left", "yaw_right", "pitch_up", "pitch_down", "roll_left", "roll_right")


def _smoothstep(x: np.ndarray | float) -> np.ndarray | float:
    t = np.clip(x, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _smoothstep5(x: np.ndarray | float) -> np.ndarray | float:
    t = np.clip(x, 0.0, 1.0)
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def _read_dna_neck_blend_targets(agymesh_path: Path, wanted_names: set[str]) -> tuple[np.ndarray, np.ndarray, dict[str, np.ndarray]]:
    """Read `head_lod0_mesh` positions, triangles, and requested blend targets from `mesh-0.agymesh`."""
    b = agymesh_path.read_bytes()
    assert b[:8] == b"AGYMESH1"
    ver, mi, nv, nuv, nnrm, nlay, nfaces, ntris, max_inf, nbt = struct.unpack_from("<10I", b, 8)
    off = 48
    pos = np.frombuffer(b, dtype="<f4", count=nv * 3, offset=off).reshape(nv, 3).astype(np.float64)
    off += nv * 12 + nuv * 8 + nnrm * 12
    lpos = np.frombuffer(b, dtype="<u4", count=nlay, offset=off).copy()
    off += nlay * 12
    tris_lay = np.frombuffer(b, dtype="<u4", count=ntris * 3, offset=off).reshape(ntris, 3)
    tris_v = lpos[tris_lay].astype(np.int32)
    off += ntris * 12 + nv * 8 * 2 + nv * 8 * 4

    targets: dict[str, np.ndarray] = {}
    for _ in range(nbt):
        nm = b[off : off + 64].split(b"\x00", 1)[0].decode("utf-8", "ignore")
        ch32, nact = struct.unpack_from("<2I", b, off + 64)
        off += 72
        if nm in wanted_names and nact > 0:
            vidx = np.frombuffer(b, dtype="<u4", count=nact, offset=off)
            d_raw = np.frombuffer(b, dtype="<f4", count=nact * 3, offset=off + nact * 4).reshape(nact, 3)
            full = np.zeros((nv, 3), dtype=np.float64)
            full[vidx] = d_raw
            targets[nm] = full
        off += nact * 16
    return pos, tris_v, targets


def _compute_vertex_normals(pos: np.ndarray, tris: np.ndarray) -> np.ndarray:
    fn = np.cross(pos[tris[:, 1]] - pos[tris[:, 0]], pos[tris[:, 2]] - pos[tris[:, 0]])
    vn = np.zeros_like(pos, dtype=np.float64)
    for k in range(3):
        np.add.at(vn, tris[:, k], fn)
    return vn / np.maximum(np.linalg.norm(vn, axis=1, keepdims=True), 1e-8)


def _anatomical_channels(
    neck_pos: np.ndarray,
    neck_nrm: np.ndarray,
    neck_tau: np.ndarray,
    neck_free_mask: np.ndarray,
    collar_pts: np.ndarray,
    ear_pts: np.ndarray | None,
    gender: str,
) -> np.ndarray:
    """Compute 6 universal anatomical PSD channels (SCM, platysma, larynx, nuchal, scalene, LBS anti-collapse)."""
    n_v = len(neck_pos)
    out = np.zeros((6, n_v, 3), dtype=np.float64)

    center = collar_pts.mean(axis=0)
    ring_xy = collar_pts[:, :2] - center[:2]
    r_col = float(np.linalg.norm(ring_xy, axis=1).mean())
    if r_col < 1e-4:
        return out

    # Cylindrical coordinates around collar axis: theta=0 at anterior midline (+Y), +theta = right (+X), -theta = left (-X)
    rel_xy = neck_pos[:, :2] - center[:2]
    rho = np.linalg.norm(rel_xy, axis=1)
    rad_dir = np.zeros((n_v, 3), dtype=np.float64)
    rad_dir[:, :2] = rel_xy / np.maximum(rho[:, None], 1e-6)
    theta = np.arctan2(rel_xy[:, 0], rel_xy[:, 1])  # radians in [-pi, pi]

    # Normalized height s in [0, 1]: 0 at collar, 1 at jaw/occiput border
    s = np.clip(neck_tau, 0.0, 1.0)
    # Strict C2 boundary fade: guaranteed 0.000 on both Ring 0 (cranial border) and Ring 14 (collar),
    # and gently tapered on Ring 13 (s~0.102) so dynamic muscle displacement never kinks the welded collar.
    env_end = _smoothstep5((s - 0.02) / 0.24) * _smoothstep((1.0 - s) / 0.14) * neck_free_mask.astype(np.float64)

    # Anchor exact 3D sternal/clavicular origins on the receiving collar & mastoid insertion behind the real ear
    c_th = np.arctan2(ring_xy[:, 0], ring_xy[:, 1])
    c_ord = np.argsort(c_th)

    def collar_at(ang_rad: float) -> np.ndarray:
        return np.array([
            float(np.interp(ang_rad, c_th[c_ord], collar_pts[c_ord, 0], period=2.0 * np.pi)),
            float(np.interp(ang_rad, c_th[c_ord], collar_pts[c_ord, 1], period=2.0 * np.pi)),
            float(np.interp(ang_rad, c_th[c_ord], collar_pts[c_ord, 2], period=2.0 * np.pi)),
        ], dtype=np.float64)

    mastoid_rad = np.deg2rad(100.0)
    z_front_col = float(collar_at(0.0)[2])
    male = (gender == "male")
    z_mastoid = z_front_col + r_col * (1.38 if male else 1.56)
    r_mastoid = r_col * (0.92 if male else 0.88)
    if ear_pts is not None and len(ear_pts) > 8:
        pos_ear = ear_pts[ear_pts[:, 0] > center[0]]
        if len(pos_ear) > 4:
            ex = float(np.median(pos_ear[:, 0] - center[0]))
            ey = float(np.quantile(pos_ear[:, 1] - center[1], 0.16))
            mastoid_rad = float(np.clip(np.arctan2(ex, ey), np.deg2rad(92.0), np.deg2rad(112.0)))
            z_mastoid = float(np.quantile(ear_pts[:, 2], 0.10))

    # Calibrated amplitudes in Skyrim model units (scaled proportionally to collar radius R_c!):
    # Uses the EXACT SAME surface-geodesic SCM helix as resting anatomy (`±5.5 deg` converging near sternal notch
    # -> `~86 deg` mastoid, opening ~7-8 deg narrower than 3.5.1's first wide V, strongest near collarbone &
    # monotonically tapering upward -> zero ghost double-ridge on head turns!).
    scm_amp = r_col * (0.092 if male else 0.076)
    lbs_amp = r_col * (0.020 if male else 0.016)
    h_span = max(z_mastoid - z_front_col, r_col * 1.25)
    u_z = np.clip((neck_pos[:, 2] - z_front_col) / h_span, 0.0, 1.0)
    th_top = float(np.clip(mastoid_rad - np.deg2rad(3.0), np.deg2rad(94.0), np.deg2rad(102.0)))
    th_stern = np.deg2rad(5.5) + (u_z ** 0.81) * (th_top - np.deg2rad(5.5))
    th_clav = th_stern + np.deg2rad(19.0) * (1.0 - _smoothstep(u_z / 0.44))
    w_stern = np.deg2rad(6.6 + 7.4 * u_z)
    w_clav = np.deg2rad(10.5 + 5.0 * u_z)

    taper_st = (
        _smoothstep(s / 0.20)
        * np.exp(-0.5 * (np.maximum(u_z - 0.16, 0.0) / (0.31 if male else 0.27)) ** 2)
        * (1.0 - _smoothstep((u_z - 0.54) / 0.26))
    )
    taper_cl = (
        _smoothstep(s / 0.20)
        * np.exp(-0.5 * (np.maximum(u_z - 0.14, 0.0) / 0.18) ** 2)
        * (1.0 - _smoothstep((u_z - 0.30) / 0.20))
    )

    def scm_fields(side_sign: float) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
        """Evaluate surface-geodesic SCM tendon ridge & flanking hollows on one side (+1 right, -1 left)."""
        a_act = side_sign * theta
        side_w = _smoothstep((a_act + np.deg2rad(4.0)) / np.deg2rad(10.0))
        cord_st = np.exp(-0.5 * ((a_act - th_stern) / w_stern) ** 2) * taper_st
        cord_cl = np.exp(-0.5 * ((a_act - th_clav) / w_clav) ** 2) * taper_cl

        # Keep lateral/back ear-line smooth (zero corner bump under earlobe on 45-50 deg turns!)
        mastoid_fade = 1.0 - (0.35 if male else 0.72) * _smoothstep((a_act - np.deg2rad(64.0)) / np.deg2rad(22.0))
        ridge = side_w * mastoid_fade * (0.94 * cord_st + 0.28 * cord_cl)

        # Medial suprasternal hollow tucked right between the converging lower sternal tendons!
        hollow_med = (
            np.exp(-0.5 * ((a_act - np.maximum(th_stern - np.deg2rad(12.0), 0.0)) / np.deg2rad(9.0)) ** 2)
            * _smoothstep(s / 0.12)
            * (1.0 - _smoothstep((u_z - 0.18) / 0.26))
        )

        # Lateral supraclavicular hollow strictly anterior-lateral near clavicle (`|th| < 58 deg`)
        sil_guard = 1.0 - _smoothstep((a_act - np.deg2rad(48.0)) / np.deg2rad(16.0))
        hollow_lat = (
            side_w * sil_guard
            * np.exp(-0.5 * ((a_act - (th_clav + np.deg2rad(13.0))) / np.deg2rad(11.0)) ** 2)
            * _smoothstep(s / 0.13)
            * (1.0 - _smoothstep((u_z - 0.26) / 0.22))
        )
        return ridge, hollow_med, hollow_lat, cord_st

    ridge_r, med_r, lat_r, st_r = scm_fields(+1.0)
    ridge_l, med_l, lat_l, st_l = scm_fields(-1.0)

    # Bilateral SCM dual-head helper: sign=+1 -> right SCM (active on yaw_left), sign=-1 -> left SCM (active on yaw_right)
    def build_yaw_channel(active_sign: float) -> np.ndarray:
        if active_sign > 0.0:
            scm_ridge, hollow_med, hollow_lat, relax_cord = ridge_r, med_r, lat_r, ridge_l
        else:
            scm_ridge, hollow_med, hollow_lat, relax_cord = ridge_l, med_l, lat_l, ridge_r

        # LBS 2-bone volume-preserving radial anti-collapse on lateral/posterior twisting cylinder
        anti_collapse = 4.0 * s * (1.0 - s) * (0.45 + 0.55 * np.sin(theta) ** 2)

        n_disp = scm_amp * (scm_ridge - 0.34 * hollow_med - 0.28 * hollow_lat - 0.14 * relax_cord)
        r_disp = lbs_amp * anti_collapse
        disp = (n_disp * env_end)[:, None] * neck_nrm + (r_disp * env_end)[:, None] * rad_dir
        disp[:, 2] += (0.16 * scm_amp * scm_ridge * env_end)
        return disp

    # 0: yaw_left (head turns LEFT -> right SCM +1 contracts!)
    out[0] = build_yaw_channel(+1.0)
    # 1: yaw_right (head turns RIGHT -> left SCM -1 contracts!)
    out[1] = build_yaw_channel(-1.0)

    # 2: pitch_up (chin lifts -> bilateral lower SCM sternal V-tendons tauten + suprasternal hollow deepens)
    abs_th = np.abs(theta)
    bi_scm = np.clip(ridge_r + ridge_l, 0.0, 1.0)
    jugular_pit = np.exp(-0.5 * (abs_th / np.deg2rad(13.0)) ** 2) * (1.0 - _smoothstep((s - 0.06) / 0.28))
    amp_up = r_col * (0.040 if male else 0.028)
    n_up = amp_up * (0.76 * bi_scm - 0.52 * jugular_pit) * env_end
    out[2] = n_up[:, None] * neck_nrm

    # 3: pitch_down (chin tucks -> soft anterior throat compression, slight posterior nuchal tendon tension)
    front_m = np.exp(-0.5 * (abs_th / np.deg2rad(42.0)) ** 2)
    rear_m = np.exp(-0.5 * ((np.pi - abs_th) / np.deg2rad(30.0)) ** 2)
    amp_dn = r_col * (0.032 if male else 0.024)
    n_dn = amp_dn * (-0.45 * front_m * _smoothstep((s - 0.35) / 0.45) + 0.40 * rear_m * 4.0 * s * (1.0 - s)) * env_end
    out[3] = n_dn[:, None] * neck_nrm

    # 4: roll_left (head tilts left -> right lateral scalene/SCM stretches smoothly, left flank preserves volume)
    def build_roll_channel(stretch_sign: float) -> np.ndarray:
        a_s = stretch_sign * theta
        lat_cord = np.exp(-0.5 * ((a_s - np.deg2rad(76.0)) / np.deg2rad(18.0)) ** 2)
        lat_opp = np.exp(-0.5 * ((a_s + np.deg2rad(76.0)) / np.deg2rad(22.0)) ** 2)
        amp_r = r_col * (0.038 if male else 0.028)
        n_r = amp_r * (0.75 * lat_cord + 0.22 * lat_opp * 4.0 * s * (1.0 - s)) * env_end
        return n_r[:, None] * neck_nrm

    out[4] = build_roll_channel(+1.0)
    out[5] = build_roll_channel(-1.0)
    return out


def _extract_dna_channels(
    agymesh_path: Path,
    neck_pos: np.ndarray,
    neck_nrm: np.ndarray,
    neck_tau: np.ndarray,
    neck_free_mask: np.ndarray,
    scale_f: float,
    dz_extra: float,
    rig_shift: np.ndarray | None,
    head_frame: dict | None,
) -> np.ndarray | None:
    """Transfer pure local 4D-scanned MetaHuman muscle relief (`neck_mastoidContract`, `neck_stretch`,
    `neck_throatUp/Down`) projected onto local surface normals so Skyrim's skeleton handles rigid yaw/pitch
    while DNA contributes authentic local SCM tendon & throat relief with zero submental chin bunching."""
    if not agymesh_path or not agymesh_path.is_file():
        return None
    wanted = {
        "neck_mastoidContract_R", "neck_mastoidContract_L",
        "neck_stretch_R", "neck_stretch_L",
        "neck_throatUp", "neck_throatDown",
    }
    raw_pos, tris_v, bts = _read_dna_neck_blend_targets(agymesh_path, wanted)
    if not bts:
        return None

    # Transform DNA vertices into this character's exact Skyrim Face coordinate space!
    v_sky = np.c_[raw_pos, np.ones(len(raw_pos))] @ dna.FIT_4X3_DNA_TO_SKYRIM
    if rig_shift is not None:
        v_sky = v_sky + np.asarray(rig_shift, dtype=np.float64)[None, :]
    linear = np.eye(3) if not head_frame else np.asarray(head_frame["linear"])
    if head_frame:
        v_sky = v_sky @ linear + head_frame["translation"]
    piv = np.asarray(m3b.CANON_HEAD_PIVOT, dtype=np.float64)
    v_char = piv[None, :] + scale_f * (v_sky - piv[None, :]) + np.array([0.0, 0.0, dz_extra])[None, :]

    # Linear delta transform from DNA cm -> character Skyrim units
    M_lin = (dna.FIT_4X3_DNA_TO_SKYRIM[:3, :3] @ linear) * scale_f

    def get_bt(name: str) -> np.ndarray:
        d = bts.get(name)
        if d is None:
            return np.zeros((len(raw_pos), 3), dtype=np.float64)
        return d @ M_lin

    # Closest-point barycentric correspondence from our structured neck onto DNA head_lod0_mesh
    _, tri_idx, bary, _, dist = closest_points_on_triangles(neck_pos, v_char, tris_v)
    valid_w = (1.0 - _smoothstep((dist - 1.2) / 1.0))
    s = np.clip(neck_tau, 0.0, 1.0)
    # Fade smoothly to 0 at collar (s->0, gentle on Ring 13) AND clear of the submental jaw fold (s>0.82)
    env_end = _smoothstep5((s - 0.02) / 0.24) * _smoothstep((0.86 - s) / 0.22) * neck_free_mask.astype(np.float64) * valid_w

    def transfer_normal_relief(delta_dna: np.ndarray, cap: float = 0.16) -> np.ndarray:
        tri_d = delta_dna[tris_v[tri_idx]]
        sampled = np.einsum("ij,ijk->ik", bary, tri_d)
        # Project onto local surface normal -> pure radial muscle relief (zero rigid yaw/chin drift!)
        proj_n = np.sum(sampled * neck_nrm, axis=1)
        proj_n = np.clip(proj_n, -cap, cap)
        return (proj_n * env_end)[:, None] * neck_nrm

    ch_dna = np.zeros((6, len(neck_pos), 3), dtype=np.float64)
    ch_dna[0] = transfer_normal_relief(0.85 * get_bt("neck_mastoidContract_R") + 0.25 * get_bt("neck_stretch_R"), cap=0.16)
    ch_dna[1] = transfer_normal_relief(0.85 * get_bt("neck_mastoidContract_L") + 0.25 * get_bt("neck_stretch_L"), cap=0.16)
    ch_dna[2] = transfer_normal_relief(0.55 * get_bt("neck_throatUp"), cap=0.10)
    ch_dna[3] = transfer_normal_relief(0.55 * get_bt("neck_throatDown"), cap=0.08)
    ch_dna[4] = transfer_normal_relief(0.35 * get_bt("neck_stretch_R"), cap=0.10)
    ch_dna[5] = transfer_normal_relief(0.35 * get_bt("neck_stretch_L"), cap=0.10)
    return ch_dna


def bake_neck_muscle_psd(
    out_path: Path,
    face_pos: np.ndarray,
    face_tris: np.ndarray,
    face_uv: np.ndarray,
    render_vertex_class: np.ndarray,
    neck_tau_render: np.ndarray,
    gender: str,
    *,
    ear_pts: np.ndarray | None = None,
    dna_agymesh: Path | None = None,
    scale_f: float = 0.960,
    dz_extra: float = 0.0,
    rig_shift: np.ndarray | None = None,
    head_frame: dict | None = None,
) -> dict:
    """Bake & serialize `NeckMusclePSD.bin` (`AGYPSD01`) for runtime per-frame dynamic neck muscles & normals."""
    pos = np.asarray(face_pos, dtype=np.float64)
    tris = np.asarray(face_tris, dtype=np.int32)
    uv = np.asarray(face_uv, dtype=np.float32)
    cls = np.asarray(render_vertex_class, dtype=np.int32)
    nv_head = len(pos)

    # Identify all triangles touching at least one free neck vertex (`0 <= cls < 1000`)
    is_free_ren = (cls >= 0) & (cls < 1000)
    is_collar_ren = (cls >= 1000) & (cls < 1026)
    neck_tri_mask = np.any(is_free_ren[tris] | is_collar_ren[tris], axis=1)
    neck_tris_global = tris[neck_tri_mask]

    neck_vert_indices = np.unique(neck_tris_global).astype(np.int32)
    n_nv = len(neck_vert_indices)
    n_nt = len(neck_tris_global)
    assert n_nv > 0 and n_nt > 0 and neck_vert_indices.max() < 65535

    global_to_local = np.full(nv_head, -1, dtype=np.int32)
    global_to_local[neck_vert_indices] = np.arange(n_nv, dtype=np.int32)
    neck_tris_local = global_to_local[neck_tris_global].astype(np.uint16)

    neck_pos = pos[neck_vert_indices]
    neck_uv = uv[neck_vert_indices]
    neck_tau = np.asarray(neck_tau_render, dtype=np.float64)[neck_vert_indices]
    neck_free_mask = is_free_ren[neck_vert_indices]

    # Pair exact posterior UV-seam duplicate vertices so runtime dynamic normals weld with 0.000 deg seam!
    weld_pair = np.full(n_nv, 0xFFFF, dtype=np.uint16)
    tree_n = cKDTree(neck_pos)
    pairs = tree_n.query_pairs(1e-4)
    for a, b in pairs:
        if weld_pair[a] == 0xFFFF and weld_pair[b] == 0xFFFF:
            weld_pair[a] = np.uint16(b)
            weld_pair[b] = np.uint16(a)

    # Compute smooth welded normals on the neck vertices for anatomical muscle displacement direction
    vn_full = _compute_vertex_normals(pos, tris)
    neck_nrm = vn_full[neck_vert_indices].copy()
    for a, b in pairs:
        avg_n = neck_nrm[a] + neck_nrm[b]
        al = float(np.linalg.norm(avg_n))
        if al > 1e-8:
            neck_nrm[a] = avg_n / al
            neck_nrm[b] = avg_n / al

    collar_pts = pos[is_collar_ren]
    # Deduplicate physical 26 collar vertices
    _, c_first = np.unique(np.round(collar_pts, 4), axis=0, return_index=True)
    collar_pts = collar_pts[c_first]

    ch_anat = _anatomical_channels(neck_pos, neck_nrm, neck_tau, neck_free_mask, collar_pts, ear_pts, gender)
    ch_dna = _extract_dna_channels(dna_agymesh, neck_pos, neck_nrm, neck_tau, neck_free_mask, scale_f, dz_extra, rig_shift, head_frame) if dna_agymesh else None

    if ch_dna is not None:
        # Fuse 25% local 4D-scanned MetaHuman normal relief + 90% calibrated bottom-strong V-helix SCM & LBS anti-collapse!
        channels = 0.25 * ch_dna + 0.90 * ch_anat
        source_mode = "hybrid_dna_anatomical"
    else:
        channels = ch_anat
        source_mode = "universal_anatomical"

    # Enforce EXACT pair equality across posterior UV seam and EXACT 0.000 on fixed border/collar vertices!
    channels[:, ~neck_free_mask, :] = 0.0
    for a, b in pairs:
        avg_d = 0.5 * (channels[:, a, :] + channels[:, b, :])
        channels[:, a, :] = avg_d
        channels[:, b, :] = avg_d

    # Quantize 6 channels to int16 with per-channel float32 scale
    scales = np.zeros(6, dtype=np.float32)
    q_deltas = np.zeros((6, n_nv, 3), dtype="<i2")
    peaks = {}
    for ci, cname in enumerate(CHANNEL_NAMES):
        mx = float(np.max(np.abs(channels[ci])))
        peaks[cname] = round(float(np.max(np.linalg.norm(channels[ci], axis=1))), 4)
        sc = (mx / 32767.0) if mx > 1e-8 else 1.0
        scales[ci] = np.float32(sc)
        if mx > 1e-8:
            q_deltas[ci] = np.rint(np.clip(channels[ci] / sc, -32767.0, 32767.0)).astype("<i2")

    # Pack compact AGYPSD01 binary (64-byte header)
    header = struct.pack(
        "<8s7I6fI",
        b"AGYPSD01",
        1,
        nv_head,
        n_nv,
        int(neck_free_mask.sum()),
        n_nt,
        6,
        0,
        *[float(s) for s in scales],
        0,
    )
    assert len(header) == 64
    payload = (
        header
        + neck_vert_indices.astype("<u2").tobytes()
        + weld_pair.astype("<u2").tobytes()
        + neck_tris_local.astype("<u2").tobytes()
        + neck_uv.astype("<f4").tobytes()
        + neck_free_mask.astype(np.uint8).tobytes()
        + q_deltas.tobytes()
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(payload)
    return {
        "schema": "AGYPSD01",
        "source": source_mode,
        "bytes": len(payload),
        "neck_verts": n_nv,
        "active_free_verts": int(neck_free_mask.sum()),
        "neck_tris": n_nt,
        "channel_peaks": peaks,
    }
