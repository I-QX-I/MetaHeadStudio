"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
import hashlib
import struct
import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt
from scipy.sparse import diags
from scipy.sparse.linalg import spsolve
from scipy.spatial import cKDTree
import build_agy_m1_materials_and_subparts as m1
import build_agy_m3_neck_and_sculpt_basis as m3b
import nif_sections as brh

from nif_skin_layout_v15 import layout as nif_layout
from raw47 import raw_shape

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))
FEMALE_W100_NIF = KIT / "body-fixtures/3ba_femalebody_1.nif"
HIMBO_W100_NIF = KIT / "body-fixtures/himbo_malebody_1.nif"


def minimal_so3_rotation(u_from: np.ndarray, u_to: np.ndarray) -> np.ndarray:
    a = u_from / max(float(np.linalg.norm(u_from)), 1e-8)
    b = u_to / max(float(np.linalg.norm(u_to)), 1e-8)
    v = np.cross(a, b)
    c = float(np.dot(a, b))
    if c < -0.9999:
        ortho = np.array([1.0, 0.0, 0.0]) if abs(a[0]) < 0.9 else np.array([0.0, 1.0, 0.0])
        ax = np.cross(a, ortho)
        ax /= max(float(np.linalg.norm(ax)), 1e-8)
        return 2.0 * np.outer(ax, ax) - np.eye(3)
    K = np.array([[0.0, -v[2], v[1]], [v[2], 0.0, -v[0]], [-v[1], v[0], 0.0]], dtype=np.float64)
    return np.eye(3, dtype=np.float64) + K + (K @ K) / max(1.0 + c, 1e-6)


def _canonical_head_collar_26() -> tuple[np.ndarray, np.ndarray]:
    """Returns `(collar_head_rest_26, head_bind_spn2_inv)` in canonical head space."""
    src_attr = np.load(m3b.SRC_ATTR_NPZ)
    head_bind_spn2_inv = np.linalg.inv(src_attr["bind"][0].astype(np.float64))
    td_head = m3b.read_tri(m3b.PART_SPECS[0][1])
    ref_head_render = td_head["pos"].astype(np.float64)
    _, first_idx, weld = np.unique(np.round(ref_head_render, 5), axis=0, return_index=True, return_inverse=True)
    ref_phys = ref_head_render[first_idx]
    cyc_h, _ = m3b.extract_ordered_collar_cycle(ref_phys, weld[td_head["faces"]])
    return ref_phys[cyc_h], head_bind_spn2_inv


def extract_ordered_26_collar_with_normals(body_nif: Path) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Returns `(collar_pos_26, inward_delta_26, collar_smooth_nrm_26)` in head space aligned to canonical 26-cycle."""
    collar_head_rest, head_bind_spn2_inv = _canonical_head_collar_26()
    shapes = m3b.parse_sse_skinned_nif(body_nif)
    sh = next((s for s in shapes if "Body" in s["name"] or s["name"] == "3BA"), shapes[0])
    if "NPC Spine2 [Spn2]" in sh["skin_to_bone"]:
        M_bh = head_bind_spn2_inv @ sh["skin_to_bone"]["NPC Spine2 [Spn2]"]
        b_pos = sh["pos"].astype(np.float64) @ M_bh[:3, :3].T + M_bh[:3, 3]
    else:
        b_pos = sh["pos"].astype(np.float64)
    b_tris = sh["tris"]
    b_nrm, _, _ = brh.compute_smooth_normals_and_tangents(b_pos.astype(np.float32), sh["uv"].astype(np.float32), b_tris)

    cyc_b, inward_raw = m3b.extract_ordered_collar_cycle(b_pos, b_tris)
    assert len(cyc_b) == 26, f"Expected 26 collar vertices on {body_nif.name}, got {len(cyc_b)}"
    base_ix = np.arange(26)
    best_perm = min(
        (np.roll(base_ix[::-1] if rev else base_ix, s) for rev in (False, True) for s in range(26)),
        key=lambda p: float(np.mean(np.sum((b_pos[cyc_b][p] - collar_head_rest) ** 2, axis=1))),
    )
    return b_pos[cyc_b][best_perm], inward_raw[best_perm], b_nrm[cyc_b][best_perm].astype(np.float64)


def standard_collar(gender):
    """Load the registered neck interface, with a fallback for older local kits."""
    if gender not in ("male", "female"):
        raise ValueError("Invalid collar profile")
    file = KIT / "topology" / f"collar-{gender}.npz"
    if not file.exists():
        return extract_ordered_26_collar_with_normals(HIMBO_W100_NIF if gender == "male" else FEMALE_W100_NIF)
    with np.load(file, allow_pickle=False) as table:
        values = tuple(table[key] for key in ("position", "inward", "normal"))
    if any(v.shape != (26, 3) or v.dtype != np.float64 or not np.isfinite(v).all() for v in values):
        raise ValueError(f"Invalid neck parameters in {file.name}")
    return values


def solve_welded_head_and_subparts_v2(
    target_dna_sky: dict[str, dict],
    anchor_dna_indices: np.ndarray,
    scale_f: float,
    target_collar_26: np.ndarray | None = None,
    target_inward_26: np.ndarray | None = None,
    target_collar_nrm_26: np.ndarray | None = None,
    dz_extra: float = 0.0,
    lash_curl_boost: float = 0.0,
    reference_gender: str | None = None,
    neck_profile: dict | None = None,
    ear_tuck_degrees: float = 0,
    ear_position_profile: str = "authored",
) -> dict:
    """
    Universal v2.0 head/neck shell solver with `SO(3)` trapezius-slope alignment on `ring1`
    and 4-ring C2 boundary-normal welding across the 26-vertex collar seam.
    """
    head_npz = np.load(m3b.HEAD_NPZ)
    scalp_npz = np.load(m3b.SCALP_NPZ)
    td_head = m3b.read_tri(m3b.PART_SPECS[0][1])
    ref_head_render = td_head["pos"].astype(np.float64)
    hf = td_head["faces"]

    _, first_idx, weld = np.unique(np.round(ref_head_render, 5), axis=0, return_index=True, return_inverse=True)
    n_phys = len(first_idx)
    ref_phys_pos = ref_head_render[first_idx].copy()
    phys_faces = weld[hf]

    render_anchor = head_npz["source_face_anchor"].astype(bool)
    if "ring_render_offsets" in head_npz:
        r_offs = head_npz["ring_render_offsets"]
        render_bound = np.zeros(len(ref_head_render), dtype=bool)
        render_bound[int(r_offs[-2]) : int(r_offs[-1])] = True
    else:
        render_bound = np.isin(head_npz["source_head_vertex"], head_npz["source_head_boundary"])
    phys_anchor = np.zeros(n_phys, dtype=bool)
    phys_bound = np.zeros(n_phys, dtype=bool)
    np.logical_or.at(phys_anchor, weld, render_anchor)
    np.logical_or.at(phys_bound, weld, render_bound)
    phys_anchor &= ~phys_bound
    free_ids = np.flatnonzero(~(phys_anchor | phys_bound)).astype(np.int32)

    tg_hd_verts = target_dna_sky["head_lod0_mesh"]["verts_sky"]

    piv = m3b.CANON_HEAD_PIVOT.copy()
    dz_settle = float(m3b.CANON_HEAD_DZ) + float(dz_extra)

    def sim_map(pts: np.ndarray) -> np.ndarray:
        return piv[None, :] + scale_f * (pts - piv[None, :]) + np.array([[0.0, 0.0, dz_settle]])

    anc_pids = np.flatnonzero(phys_anchor)
    anc_dna_vids = anchor_dna_indices
    if len(anc_dna_vids) != len(anc_pids) or int(anc_dna_vids.max()) >= len(tg_hd_verts):
        raise ValueError("DNA face topology does not match the selected binding profile")

    valid_pf = (phys_faces[:, 0] != phys_faces[:, 1]) & (phys_faces[:, 1] != phys_faces[:, 2]) & (phys_faces[:, 0] != phys_faces[:, 2])
    adj_p = {i: set() for i in range(n_phys)}
    for a, b, c in phys_faces[valid_pf]:
        adj_p[int(a)].update((int(b), int(c)))
        adj_p[int(b)].update((int(a), int(c)))
        adj_p[int(c)].update((int(a), int(b)))
    collar_ordered_26, _ = m3b.extract_ordered_collar_cycle(ref_phys_pos, phys_faces)
    collar_set = set(map(int, collar_ordered_26))

    ring1_candidates = {nb for bi in collar_ordered_26 for nb in adj_p[int(bi)] if nb not in collar_set}
    ring1_ordered_26 = np.zeros(26, dtype=np.int32)
    used_r1 = set()
    for k, bi in enumerate(collar_ordered_26):
        nbs = [nb for nb in adj_p[int(bi)] if nb in ring1_candidates and nb not in used_r1]
        if not nbs:
            nbs = [nb for nb in ring1_candidates if nb not in used_r1]
        best_nb = min(nbs, key=lambda nb: float(np.linalg.norm(ref_phys_pos[nb] - ref_phys_pos[bi])))
        ring1_ordered_26[k] = best_nb
        used_r1.add(best_nb)

    free_lookup = {int(pid): idx for idx, pid in enumerate(free_ids)}
    collar_order_map = {int(pid): k for k, pid in enumerate(collar_ordered_26)}
    ring1_order_map = {int(pid): k for k, pid in enumerate(ring1_ordered_26)}

    A_shell = m3b.assemble_mixed_membrane_bending_shell_system(ref_phys_pos, phys_faces, free_ids, membrane_ratio=0.45)
    ring1_local = np.array([free_lookup[int(pid)] for pid in ring1_ordered_26], dtype=np.int32)
    anchor_ring_free = sorted({v for a, b, c in phys_faces[valid_pf] if any(phys_anchor[u] for u in (int(a), int(b), int(c))) for v in (int(a), int(b), int(c)) if v in free_lookup})
    anchor_ring_pids = np.array(anchor_ring_free, dtype=np.int32)
    anchor_ring_local = np.array([free_lookup[int(p)] for p in anchor_ring_pids], dtype=np.int32)

    anc_id_delta_by_pid = np.zeros((n_phys, 3), dtype=np.float64)
    anc_id_delta_by_pid[anc_pids] = tg_hd_verts[anc_dna_vids] - ref_phys_pos[anc_pids]
    anc_ring_prescale = ref_phys_pos[anchor_ring_pids].copy()
    for idx_ar, pid_ar in enumerate(anchor_ring_pids):
        anc_nbs = [nb for nb in adj_p[int(pid_ar)] if phys_anchor[nb]]
        if anc_nbs:
            anc_ring_prescale[idx_ar] += anc_id_delta_by_pid[anc_nbs].mean(axis=0)

    mean_diag = float(np.mean(A_shell.diagonal()[free_ids]))
    has_slope_target = (target_collar_26 is not None) and (target_inward_26 is not None)
    pen_r1 = (0.35 if has_slope_target else 0.25) * mean_diag
    pen_anc = 0.38 * mean_diag
    P_diag = np.zeros(len(free_ids), dtype=np.float64)
    P_diag[ring1_local] += pen_r1
    P_diag[anchor_ring_local] += pen_anc

    fixed_ids = np.flatnonzero(phys_anchor | phys_bound)
    delta_fixed = np.zeros((len(fixed_ids), 3), dtype=np.float64)
    pid_to_anc_slot = {int(pid): slot for slot, pid in enumerate(anc_pids)}
    for f_slot, pid_f in enumerate(fixed_ids):
        if phys_anchor[pid_f]:
            dna_v = anc_dna_vids[pid_to_anc_slot[int(pid_f)]]
            delta_fixed[f_slot] = sim_map(tg_hd_verts[dna_v : dna_v + 1])[0] - ref_phys_pos[pid_f]
        elif target_collar_26 is not None and int(pid_f) in collar_order_map:
            delta_fixed[f_slot] = target_collar_26[collar_order_map[int(pid_f)]] - ref_phys_pos[pid_f]

    if has_slope_target:
        _, ref_cba_inward_26, _ = standard_collar("female")
        ref_collar_26 = ref_phys_pos[collar_ordered_26]
        perim_ref = float(np.sum(np.linalg.norm(np.roll(ref_collar_26, -1, axis=0) - ref_collar_26, axis=1)))
        perim_tgt = float(np.sum(np.linalg.norm(np.roll(target_collar_26, -1, axis=0) - target_collar_26, axis=1)))
        edge_scale = float(np.clip(perim_tgt / max(perim_ref, 1e-6), 0.85, 1.25))
        ring1_delta_26 = np.zeros((26, 3), dtype=np.float64)
        for k in range(26):
            u_rest = ref_phys_pos[ring1_ordered_26[k]] - ref_collar_26[k]
            nr_len = float(np.linalg.norm(ref_cba_inward_26[k]))
            in_len = float(np.linalg.norm(target_inward_26[k]))
            if nr_len > 1e-6 and in_len > 1e-6:
                t_rest = -ref_cba_inward_26[k] / nr_len
                t_live = -target_inward_26[k] / in_len
                R_k = minimal_so3_rotation(t_rest, t_live)
                tan_delta = ((R_k @ u_rest) * edge_scale - u_rest) * 0.82
            else:
                tan_delta = np.zeros(3, dtype=np.float64)
            ring1_delta_26[k] = (target_collar_26[k] - ref_collar_26[k]) + tan_delta
    else:
        ring1_delta_26 = (target_collar_26 - ref_phys_pos[collar_ordered_26]) if target_collar_26 is not None else np.zeros((26, 3), dtype=np.float64)

    A_ff = (A_shell[free_ids][:, free_ids] + diags(P_diag)).tocsc()
    rhs = -A_shell[free_ids][:, fixed_ids] @ delta_fixed
    rhs[anchor_ring_local] += pen_anc * (sim_map(anc_ring_prescale) - ref_phys_pos[anchor_ring_pids])
    rhs[ring1_local] += pen_r1 * ring1_delta_26
    delta_free = spsolve(A_ff, rhs)

    new_phys_pos = ref_phys_pos.copy()
    new_phys_pos[fixed_ids] += delta_fixed
    new_phys_pos[free_ids] += delta_free
    # The scalp and skin weights share the authored rest surface. The subsequent
    # neck adjustment must not move the groom's frame or its root bindings.
    authored_head = new_phys_pos[weld]
    if "scalp_to_head_render" in head_npz:
        scalp_to_head_render = head_npz["scalp_to_head_render"].astype(np.uint16)
    else:
        sid_to_render = {int(sid): r_i for r_i, sid in enumerate(head_npz["source_head_vertex"])}
        scalp_to_head_render = np.array([sid_to_render[int(s)] for s in scalp_npz["source_head_vertex_ids"]], dtype=np.uint16)
    weight_adjustment = None
    weight_target = None
    fixed_skin_basis = None
    position_delta = None
    ear_position_report = {"profile":"authored"}
    face_carrier = KIT / "topology/neck_v2/DCF85_MetaHead_v2.nif"
    if not face_carrier.is_file():
        face_carrier = m3b.V297_MESHES / "DiaoChanForkV106/DCF85_MetaHead.nif"
    ear_phys_pts = None
    if reference_gender and target_collar_26 is not None:
        from face_partitions import face_partition_rows
        from nif_skin_layout_v15 import layout
        from neck_contour import fit_turn_contour

        carrier = face_carrier
        data = carrier.read_bytes()
        slots, = [face_partition_rows(data, b) for b in layout(carrier)["blocks"] if b["type"] == "BSDismemberSkinInstance"]
        template = m3b.parse_sse_skinned_nif(carrier)[0]
        ear_faces = np.repeat([slot in (43, 143) for _, slot in slots], template["partition_triangle_counts"])
        ear = set(weld[template["tris"][ear_faces]].ravel())
        ear_phys_pts = new_phys_pos[sorted(ear)].copy()
        if ear_position_profile == "skyrim":
            from ear_position import register
            eye_points = np.vstack([target_dna_sky[eye + "_lod0_mesh"]["verts_sky"]
                                    for eye in ("eyeLeft", "eyeRight")])
            partition = weld[template["tris"]]
            position_delta, ear_position_report = register(new_phys_pos, partition[ear_faces],
                partition[~ear_faces], collar_ordered_26, sim_map(eye_points),
                template["skin_to_bone"]["NPC Head [Head]"], reference_gender)
            new_phys_pos += position_delta
        elif ear_position_profile != "authored":
            raise ValueError(f"Unknown ear position profile: {ear_position_profile}")
        # The ear and its triangle neighbors share normals/tangents. Pin their UV duplicates as well.
        ear_neighbors = {v for u in ear for v in adj_p[u]}
        protected = np.union1d(np.flatnonzero(phys_anchor), sorted(ear | ear_neighbors))
        if isinstance(neck_profile, dict) and neck_profile.get("mode") == "vanilla_parametric":
            from neck_contour import apply_vanilla_surface
            unmodified = new_phys_pos[weld].astype(np.float32)
            w_vanilla = apply_vanilla_surface(
                new_phys_pos, phys_faces, free_ids, collar_ordered_26, ear, neck_profile,
                anchors=np.flatnonzero(phys_anchor),
                scalp=np.unique(weld[scalp_to_head_render]), gender=reference_gender,
                body_inward=target_inward_26,
            )
            weight_target = w_vanilla[weld]
            fixed = phys_anchor.copy()
            fixed[list(ear)] = True
            boundary_faces = phys_faces[np.any(fixed[phys_faces], axis=1) & ~np.all(fixed[phys_faces], axis=1)]
            keep_basis = np.isin(weld, np.unique(boundary_faces)) & fixed[weld]
            previous_uv = template["uv"].astype(np.float32)
            original_normal, _, _ = brh.compute_smooth_normals_and_tangents(unmodified, previous_uv, hf)
            original_basis = brh.compute_smooth_normals_and_tangents(unmodified, previous_uv, hf, provided_nrm=original_normal)
            fixed_skin_basis = keep_basis, unmodified, [channel[keep_basis] for channel in original_basis]
        else:
            fit_turn_contour(new_phys_pos, phys_faces, free_ids, collar_ordered_26, protected,
                             reference_gender, np.unique(weld[scalp_to_head_render]))
            if neck_profile is not None:
                from neck_contour import apply_surface
                unmodified = new_phys_pos[weld].astype(np.float32)
                weights = apply_surface(new_phys_pos, free_ids, collar_ordered_26, ear, neck_profile,
                                        anchors=np.flatnonzero(phys_anchor),
                                        scalp=np.unique(weld[scalp_to_head_render]), gender=reference_gender)
                from cervical_muscle import restore_muscle_volume
                restore_muscle_volume(new_phys_pos, phys_faces, free_ids, collar_ordered_26, ear,
                                      np.flatnonzero(phys_anchor), np.unique(weld[scalp_to_head_render]),
                                      reference_gender)
                weight_adjustment = weights[weld]
                # Preserve the authored tangent frame around the ear and jaw, including UV splits.
                fixed = phys_anchor.copy()
                fixed[list(ear)] = True
                boundary_faces = phys_faces[np.any(fixed[phys_faces], axis=1) & ~np.all(fixed[phys_faces], axis=1)]
                keep_basis = np.isin(weld, np.unique(boundary_faces)) & fixed[weld]
                previous_uv = template["uv"].astype(np.float32)
                original_normal, _, _ = brh.compute_smooth_normals_and_tangents(unmodified, previous_uv, hf)
                original_basis = brh.compute_smooth_normals_and_tangents(unmodified, previous_uv, hf, provided_nrm=original_normal)
                fixed_skin_basis = keep_basis, unmodified, [channel[keep_basis] for channel in original_basis]

    new_head_render = new_phys_pos[weld]
    import eye_barycentric_and_blink_solver as _ebs_nrm
    from scalp_seam import paired_edges
    _tm_nrm = _ebs_nrm.load_eye_topo_masks()
    _outer_m = _tm_nrm["outer_face_island_mask"].astype(bool)
    head_uv_top = m3b.parse_sse_skinned_nif(face_carrier)[0]["uv"].astype(np.float32)
    scalp_edges = paired_edges(hf, weld, scalp_to_head_render, _outer_m, head_uv_top, new_head_render)
    scalp_cut = np.isin(weld, np.unique(weld[scalp_edges]))
    ear_displacement = None
    if ear_tuck_degrees:
        from ear_posture import settle_pinna
        # Apply on the visible head after the cervical solve. Keep the original
        # anatomical cage for neck controls.
        partition_faces = weld[template["tris"]]
        adjustment = settle_pinna(new_phys_pos, partition_faces[ear_faces],
                                  partition_faces[~ear_faces], ear_tuck_degrees)
        if np.any(adjustment[~phys_anchor]):
            raise ValueError("The bound ear overlaps the flexible cervical shell")
        ear_displacement = adjustment[weld]
        new_head_render += ear_displacement

    if target_collar_26 is not None:
        seam_err = float(np.max(np.abs(new_phys_pos[collar_ordered_26] - target_collar_26)))
        assert seam_err < 1e-6, f"Collar seam error: {seam_err}"

    # Build 4-ring C2 welded collar normal overrides per render vertex (`1.00, 0.70, 0.38, 0.14`)
    N_hd, T_hd, B_hd = brh.compute_smooth_normals_and_tangents(new_head_render.astype(np.float32), head_uv_top, hf)
    if target_collar_nrm_26 is not None:
        r0_set = set(map(int, collar_ordered_26))
        r1_set = set(map(int, ring1_ordered_26))
        r2_set = {nb for pid1 in r1_set for nb in adj_p[pid1] if nb not in r0_set and nb not in r1_set and not phys_anchor[nb]}
        r3_set = {nb for pid2 in r2_set for nb in adj_p[pid2] if nb not in r0_set and nb not in r1_set and nb not in r2_set and not phys_anchor[nb]}
        collar_pos_now = new_phys_pos[collar_ordered_26]

        def interp_collar_nrm(pt: np.ndarray) -> np.ndarray:
            d2 = np.sum((collar_pos_now - pt[None, :]) ** 2, axis=1)
            k3 = np.argsort(d2)[:3]
            w3 = 1.0 / np.maximum(np.sqrt(d2[k3]), 0.05) ** 2
            w3 /= w3.sum()
            bn_w = np.sum(target_collar_nrm_26[k3] * w3[:, None], axis=0)
            return bn_w / max(float(np.linalg.norm(bn_w)), 1e-8)

        N_f64 = N_hd.astype(np.float64)
        # A UV or dismember split can duplicate a vertex on the same continuous
        # neck surface (including the TopFaceUV <-> extended neck chart seam!).
        # Sum the incident face area vectors from both sides so 0.000 deg normal split occurs.
        neck_y_cut = float(int(head_npz["neck_y_start"]) - 6) / 2048.0 if "neck_y_start" in head_npz else (1740.0 / 2048.0)
        neck_chart_seam = np.isin(weld, np.unique(weld[head_uv_top[:, 1] >= neck_y_cut]))
        split_skin = (np.isin(weld, free_ids) | scalp_cut | neck_chart_seam) & (np.bincount(weld)[weld] > 1)
        if split_skin.any():
            face_area = np.cross(new_head_render[hf[:, 1]] - new_head_render[hf[:, 0]],
                                 new_head_render[hf[:, 2]] - new_head_render[hf[:, 0]])
            welded_normal = np.zeros_like(new_phys_pos, dtype=np.float64)
            for corner in range(3):
                np.add.at(welded_normal, weld[hf[:, corner]], face_area)
            split_ids = np.flatnonzero(split_skin)
            summed = welded_normal[weld[split_ids]]
            length = np.linalg.norm(summed, axis=1)
            valid = length > 1e-10
            N_f64[split_ids[valid]] = summed[valid] / length[valid, None]
        for r_i, pid_w in enumerate(weld):
            ip = int(pid_w)
            if ip in collar_order_map:
                bn = target_collar_nrm_26[collar_order_map[ip]]
                N_f64[r_i] = bn / max(float(np.linalg.norm(bn)), 1e-8)
            elif ip in ring1_order_map:
                bn = target_collar_nrm_26[ring1_order_map[ip]]
                mix_n = 0.30 * N_f64[r_i] + 0.70 * bn
                N_f64[r_i] = mix_n / max(float(np.linalg.norm(mix_n)), 1e-8)
            elif ip in r2_set:
                bn = interp_collar_nrm(new_phys_pos[ip])
                mix_n = 0.62 * N_f64[r_i] + 0.38 * bn
                N_f64[r_i] = mix_n / max(float(np.linalg.norm(mix_n)), 1e-8)
            elif ip in r3_set:
                bn = interp_collar_nrm(new_phys_pos[ip])
                mix_n = 0.86 * N_f64[r_i] + 0.14 * bn
                N_f64[r_i] = mix_n / max(float(np.linalg.norm(mix_n)), 1e-8)
        N_hd, T_hd, B_hd = brh.compute_smooth_normals_and_tangents(
            new_head_render.astype(np.float32), head_uv_top, hf, provided_nrm=N_f64.astype(np.float32)
        )

    # Regularize tucked periorbital crease rest normals on `Island 0` (`ny >= +0.50`) so `geom["head_nrm"]` never has inverted sulcus normals
    _rl, _rr = _tm_nrm["ring_idx_left"], _tm_nrm["ring_idx_right"]
    _rmin = np.full(len(new_head_render), 999, dtype=np.int32)
    _rmin[_rl >= 0] = np.minimum(_rmin[_rl >= 0], _rl[_rl >= 0])
    _rmin[_rr >= 0] = np.minimum(_rmin[_rr >= 0], _rr[_rr >= 0])
    _w_rn = np.where(_outer_m & (_rmin <= 24), 1.0 - brh.smoothstep_arr(18.0, 24.0, _rmin.astype(np.float64)), 0.0)
    _ax = np.abs(new_head_render[:, 0])
    _pz = new_head_render[:, 2]
    _py = new_head_render[:, 1]
    _w_bx = (
        brh.smoothstep_arr(0.65, 1.10, _ax)
        * (1.0 - brh.smoothstep_arr(4.15, 4.95, _ax))
        * brh.smoothstep_arr(120.4, 121.3, _pz)
        * (1.0 - brh.smoothstep_arr(124.5, 125.5, _pz))
        * brh.smoothstep_arr(4.2, 5.2, _py)
    )
    _w_peri = np.where(_outer_m, np.maximum(_w_rn, _w_bx), 0.0)
    _N_p64 = N_hd.astype(np.float64).copy()
    _ny_fl = 0.50 * _w_peri
    _need_p = (_w_peri > 1e-3) & (_N_p64[:, 1] < _ny_fl)
    if np.any(_need_p):
        _nyt = _ny_fl[_need_p]
        _rxz = np.sqrt(np.maximum(1.0 - _nyt * _nyt, 1e-8))
        _cxz = np.hypot(_N_p64[_need_p, 0], _N_p64[_need_p, 2])
        _hxz = _cxz > 1e-6
        _sxz = np.where(_hxz, _rxz / np.maximum(_cxz, 1e-6), 0.0)
        _N_p64[_need_p, 0] = np.where(_hxz, _N_p64[_need_p, 0] * _sxz, 0.0)
        _N_p64[_need_p, 2] = np.where(_hxz, _N_p64[_need_p, 2] * _sxz, _rxz)
        _N_p64[_need_p, 1] = _nyt
        _N_p64[_need_p] /= np.maximum(np.linalg.norm(_N_p64[_need_p], axis=1, keepdims=True), 1e-8)
        N_hd, T_hd, B_hd = brh.compute_smooth_normals_and_tangents(
            new_head_render.astype(np.float32), head_uv_top, hf, provided_nrm=_N_p64.astype(np.float32)
        )

    if fixed_skin_basis is not None:
        keep_basis, _, original_basis = fixed_skin_basis
        # The anchored end of the occipital chart is also on the neck border.
        # Restoring its old split frame here would put the line back.
        for channel, previous in zip((N_hd, T_hd, B_hd), original_basis):
            channel[keep_basis & ~scalp_cut] = previous[~scalp_cut[keep_basis]]

    tau_phys_skin, _ = m3b.compute_cotangent_harmonic_neck_coord(
        new_phys_pos, phys_faces, phys_anchor, phys_bound, free_ids
    )
    neck_tau_render = np.clip(tau_phys_skin[weld], 0.0, 1.0)

    td_scalp = m3b.read_tri(m3b.PART_SPECS[8][1])
    offset_skull = td_scalp["pos"].astype(np.float64) - ref_head_render[scalp_to_head_render]
    new_scalp = authored_head[scalp_to_head_render] + scale_f * offset_skull
    groom_scalp = new_scalp.astype(np.float32) if ear_displacement is not None or position_delta is not None else None
    if position_delta is not None:
        new_scalp += position_delta[weld[scalp_to_head_render]]
    if ear_displacement is not None:
        new_scalp += ear_displacement[scalp_to_head_render]

    teeth_raw, _ = m3b.tuck_teeth_pharynx(target_dna_sky["teeth_lod0_mesh"]["lay_sky"].copy(), m3b.read_tri(m3b.PART_SPECS[6][1])["faces"])
    eyes_mapped = sim_map(np.vstack([target_dna_sky["eyeLeft_lod0_mesh"]["lay_sky"], target_dna_sky["eyeRight_lod0_mesh"]["lay_sky"]])).astype(np.float32)
    eyeshell_raw = sim_map(target_dna_sky["eyeshell_lod0_mesh"]["lay_sky"])
    eyeedge_raw = sim_map(target_dna_sky["eyeEdge_lod0_mesh"]["lay_sky"])
    lash_raw = sim_map(target_dna_sky["eyelashes_lod0_mesh"]["lay_sky"])

    import eye_barycentric_and_blink_solver as ebs
    seated = ebs.seat_subparts_to_face_and_eyeball(
        new_head_render, hf, eyes_mapped, eyeshell_raw, eyeedge_raw, lash_raw, lash_curl_boost=lash_curl_boost
    )
    return {
        "reference_gender": reference_gender,
        "ear_position": ear_position_report,
        "neck_weight_adjustment": weight_adjustment,
        "neck_head_weight_target": weight_target,
        "fixed_tangent_reference": fixed_skin_basis[:2] if fixed_skin_basis is not None else None,
        "skin_rest": authored_head.astype(np.float32),
        "head": new_head_render.astype(np.float32),
        "head_nrm": N_hd.astype(np.float32),
        "head_tan": T_hd.astype(np.float32),
        "head_bit": B_hd.astype(np.float32),
        "head_faces": hf,
        "scalp_chart_edges": scalp_edges,
        "deformation": {
            "physical": new_phys_pos, "faces": phys_faces, "weld": weld,
            "free": free_ids, "collar": collar_ordered_26, "ring1": ring1_ordered_26,
            "protected": phys_anchor, "edge": phys_bound, "scalp_map": scalp_to_head_render,
        },
        "neck_tau_render": neck_tau_render,
        "ear_phys_pts": ear_phys_pts,
        "scalp": new_scalp.astype(np.float32),
        "groom_scalp": groom_scalp,
        "Eyes": seated["Eyes"],
        "eyeshell": seated["eyeshell"],
        "eyeEdge": seated["eyeEdge"],
        "cartilage": sim_map(target_dna_sky["cartilage_lod0_mesh"]["lay_sky"]).astype(np.float32),
        "eyelashes": seated["eyelashes"],
        "eyeedge_bind": seated["eyeedge_bind"],
        "lash_bind": seated["lash_bind"],
        "Teeth": sim_map(teeth_raw).astype(np.float32),
        "saliva": sim_map(target_dna_sky["saliva_lod0_mesh"]["lay_sky"]).astype(np.float32),
    }


def _fit_eyeball_sphere(pts: np.ndarray) -> tuple[np.ndarray, float]:
    """Fits an exact sphere to the front corneal/scleral hemisphere of `pts` so posterior optic-cup flattening never skews center/radius!"""
    p_all = np.asarray(pts, dtype=np.float64)
    y_med = float(np.median(p_all[:, 1]))
    p = p_all[p_all[:, 1] >= y_med - 0.10]
    if len(p) < 24:
        p = p_all
    A = np.c_[2.0 * p, np.ones(len(p), dtype=np.float64)]
    rhs = np.sum(p * p, axis=1)
    sol, _, _, _ = np.linalg.lstsq(A, rhs, rcond=None)
    center = sol[:3]
    r_p95 = float(np.percentile(np.linalg.norm(p - center[None, :], axis=1), 96))
    return center, r_p95


def upgrade_pack_core_tris_blink_and_expressions(
    out_mesh_dir: Path,
    prefix: str,
    geom: dict,
    lash_shape_name: str,
    oral_reference=None,
) -> None:
    """
    Universal topological & barycentric eyelid closure and facial expression solver (R2 + R3 + R4 + R5).
    Delegates to `eye_barycentric_and_blink_solver.solve_topological_blink_and_expressions`:
      - R3: Uses topological `eye_regions.npz` (`Island 0` outer face vs `Island 4/5` orbital pouch);
            ZERO magic `6.08`/`6.02` coordinate boxes and ZERO `-0.16` socket push patch!
      - R2: Explicit medial-to-lateral `Ring 3` closure arc `C(t)` + Laplacian harmonic outer-lid propagation
            + compile-time gate (`vertical_open_gap_max <= 0.02`).
      - R5 & R4: Exact barycentric Face derivation of all 47 `.tri` morphs for `eyeEdge`, `eyeshell`, and `Lash`.
    """
    import eye_barycentric_and_blink_solver as ebs
    ebs.solve_topological_blink_and_expressions(out_mesh_dir, prefix, geom, lash_shape_name, oral_reference)


def build_pack_core_and_lash_nifs(
    pack_id: str,
    prefix: str,
    geom: dict[str, np.ndarray],
    morph_scale_ratio: float,
    out_mesh_dir: Path,
    lash_shape_name: str,
    lash_curl_boost: float = 0.0,
) -> dict:
    """
    Emits self-contained Core HeadParts (`Face`, `Eyes`, `Teeth`, `eyeshell`, `eyeEdge`, `saliva`, `cartilage`)
    + standalone silky `0x12ED` Modular 3D Eyelash (`lash_shape_name`) under `meshes/MetaHeadPacks/<pack_id>/`.
    """
    CMN = rf"textures\MetaHeadPacks\{pack_id}\subparts"
    PTEX = rf"textures\MetaHeadPacks\{pack_id}"

    # Compute exact 3D sphere centers for left/right eyeball reflection & spherical self-shading
    eye_pts = geom["Eyes"]
    lc, _ = _fit_eyeball_sphere(eye_pts[eye_pts[:, 0] < 0.0].astype(np.float64))
    rc, _ = _fit_eyeball_sphere(eye_pts[eye_pts[:, 0] >= 0.0].astype(np.float64))
    eye_ref_centers = [float(lc[0]), float(lc[1]), float(lc[2]), float(rc[0]), float(rc[1]), float(rc[2])]

    lash_pos = geom["eyelashes"].copy()
    _ = lash_curl_boost  # Applied relative to seated card follicle inside `solve_welded_head_and_subparts_v2`!

    part_jobs = [
        ("DCF85_MetaHead", f"{prefix}_Face", geom["head"], {
            "slots": {
                0: rf"{PTEX}\Head_Basecolor.dds",
                1: rf"{PTEX}\Head_Normal.dds",
                2: rf"{CMN}\Soft.dds",
                3: rf"{CMN}\DetailBody64.dds",
                6: rf"{CMN}\NoTint.dds",
                7: rf"{PTEX}\Head_Specular.dds",
            }
        }),
        ("DCF106_Eyes", f"{prefix}_Eyes", geom["Eyes"], {
            "spec_strength": 0.34,
            "eye_cubemap_scale": 0.40,
            "eye_reflect_centers": eye_ref_centers,
            "slots": {
                0: rf"{PTEX}\Eyes_Color.dds",
                1: rf"{CMN}\Eyes_Normal.dds",
                4: rf"{CMN}\EyeCubeMap.dds",
                5: rf"{CMN}\EyeMask.dds",
                7: rf"{CMN}\SubpartSpecular.dds",
            }
        }),
        ("DCF106_teeth", f"{prefix}_Teeth", geom["Teeth"], {
            "slots": {0: rf"{CMN}\Teeth_Color.dds", 1: rf"{CMN}\Teeth_Normal.dds", 7: rf"{CMN}\SubpartSpecular.dds"}
        }),
        ("DCF106_eyeshell", f"{prefix}_eyeshell", geom["eyeshell"], {
            "slots": {0: rf"{CMN}\EyeOcclusion.dds", 1: rf"{CMN}\FlatNormal.dds", 7: rf"{CMN}\SubpartSpecular.dds"}
        }),
        ("DCF106_eyeEdge", f"{prefix}_eyeEdge", geom["eyeEdge"], {
            "spec_strength": 0.04,
            "slots": {0: rf"{CMN}\TearMeniscus_Color.dds", 1: rf"{CMN}\TearMeniscus_Normal.dds", 7: rf"{CMN}\SubpartSpecular.dds"},
        }),
        ("DCF106_saliva", f"{prefix}_saliva", geom["saliva"], {
            "spec_strength": 0.24,
            "slots": {0: rf"{CMN}\SalivaMeniscus_Color.dds", 1: rf"{CMN}\SalivaMeniscus_Normal.dds", 7: rf"{CMN}\SubpartSpecular.dds"},
        }),
        ("DCF106_cartilage", f"{prefix}_cartilage", geom["cartilage"], {
            "spec_strength": 0.18,
            "slots": {0: rf"{CMN}\Cartilage_Color.dds", 1: rf"{CMN}\Cartilage_Normal.dds", 7: rf"{CMN}\SubpartSpecular.dds"},
        }),
        ("DCF106_eyelashes", lash_shape_name, lash_pos, {
            "spec_strength": 0.02,
            "slots": {0: rf"{PTEX}\Eyelashes_Color.dds", 1: rf"{CMN}\FlatNormal.dds", 7: rf"{CMN}\SubpartSpecular.dds"}
        }),
    ]

    out_mesh_dir.mkdir(parents=True, exist_ok=True)
    for src_name, dst_name, new_pos, mat_rule in part_jobs:
        if src_name == "DCF85_MetaHead" and (KIT / "topology/neck_v2/DCF85_MetaHead_v2.nif").is_file():
            src_nif = KIT / "topology/neck_v2/DCF85_MetaHead_v2.nif"
            src_tri = KIT / "topology/neck_v2/DCF85_MetaHead_v2.tri"
        else:
            src_nif = KIT / f"export/DiaoChanForkV106/{src_name}.nif"
            src_tri = KIT / f"export/DiaoChanForkV106/{src_name}.tri"

        if dst_name == f"{prefix}_Face":
            oral_reference = (src_tri, morph_scale_ratio)

        tmp_pos_nif = out_mesh_dir / f"_{dst_name}_pos.nif"
        m3b.patch_nif_shape_positions(src_nif, tmp_pos_nif, {src_name: new_pos})

        # Write true 3D convex spherical vertex normals & tangents onto `<prefix>_Eyes.nif` so the eyeball globe
        # receives genuine 3D spherical Lambertian, Ambient, and Specular lighting across Vanilla, ENB, and CS!
        if dst_name == f"{prefix}_Eyes":
            sh_eye = m3b.parse_sse_skinned_nif(tmp_pos_nif)[0]
            e_p64 = new_pos.astype(np.float64)
            n_sph = np.zeros_like(e_p64)
            m_el = e_p64[:, 0] < 0.0
            n_sph[m_el] = e_p64[m_el] - lc[None, :]
            n_sph[~m_el] = e_p64[~m_el] - rc[None, :]
            n_sph /= np.maximum(np.linalg.norm(n_sph, axis=1, keepdims=True), 1e-8)
            N_e, T_ue, B_ve = brh.compute_smooth_normals_and_tangents(
                new_pos.astype(np.float32), sh_eye["uv"].astype(np.float32), sh_eye["tris"], provided_nrm=n_sph.astype(np.float32)
            )
            l_ey = nif_layout(tmp_pos_nif)
            dyn_ey_id = next(b["id"] for b in l_ey["blocks"] if b["type"] in ("BSDynamicTriShape", "BSTriShape"))
            sp_ey = next((b for b in l_ey["blocks"] if b["type"] == "NiSkinPartition"), None)
            desc_ey, _ = raw_shape(tmp_pos_nif, dyn_ey_id)
            raw_ey = bytearray(tmp_pos_nif.read_bytes())
            if desc_ey.get("dynamic_positions_offset") is not None:
                doff_e = desc_ey["dynamic_positions_offset"]
                nv_e = desc_ey["vertices"]
                dyn_e = np.frombuffer(raw_ey, dtype="<f4", count=nv_e * 4, offset=doff_e).reshape(nv_e, 4).copy()
                dyn_e[:, 3] = T_ue[:, 0]
                raw_ey[doff_e : doff_e + nv_e * 16] = dyn_e.tobytes()
            if sp_ey is not None:
                pat_e = sp_ey["offset"]
                _, dsz_e, str_e, _ = struct.unpack_from("<IIIQ", raw_ey, pat_e)
                nv_e = dsz_e // str_e
                vs_e = np.frombuffer(raw_ey, dtype=np.uint8, count=dsz_e, offset=pat_e + 20).reshape(nv_e, str_e).copy()
                if str_e in (24, 28):
                    vs_e[:, 4:7] = np.rint(np.clip((N_e * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                    vs_e[:, 7] = np.rint(np.clip((T_ue[:, 1] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                    vs_e[:, 8:11] = np.rint(np.clip((B_ve * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                    vs_e[:, 11] = np.rint(np.clip((T_ue[:, 2] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                    raw_ey[pat_e + 20 : pat_e + 20 + dsz_e] = vs_e.tobytes()
            tmp_pos_nif.write_bytes(bytes(raw_ey))

        # Write exact welded collar normals + Creation Engine `Lighting.hlsl` tangent basis (`raw47.py` contract:
        # `bitangent_named_in_nif = T_u (dP/du)`, `tangent_named_in_nif = B_v (dP/dv)`, `normal = N`)
        # AND P2-2 4-ring topological collar skinning weight transfer (`[1.00, 0.68, 0.36, 0.14]`) into `<prefix>_Face.nif`!
        if dst_name == f"{prefix}_Face":
            N, T_u, B_v = geom["head_nrm"], geom["head_tan"], geom["head_bit"]
            raw_b = bytearray(tmp_pos_nif.read_bytes())
            desc_r, z_raw = raw_shape(tmp_pos_nif, 4)
            nv = desc_r["vertices"]
            doff = desc_r["dynamic_positions_offset"]
            dyn = np.frombuffer(raw_b, dtype="<f4", count=nv * 4, offset=doff).reshape(nv, 4).copy()
            dyn[:, 3] = T_u[:, 0]
            raw_b[doff : doff + nv * 16] = dyn.tobytes()

            # Compute smooth 4-ring collar skinning blend toward body collar `[1.0, 0.0, 0.0]` (`Spine2, Neck, Head`)
            sh_face = m3b.parse_sse_skinned_nif(tmp_pos_nif)[0]
            _, first_i_w, weld_w = np.unique(np.round(new_pos, 4), axis=0, return_index=True, return_inverse=True)
            phys_p = new_pos[first_i_w]
            phys_t = weld_w[sh_face["tris"]]
            val_t = (phys_t[:, 0] != phys_t[:, 1]) & (phys_t[:, 1] != phys_t[:, 2]) & (phys_t[:, 0] != phys_t[:, 2])
            tt_p = phys_t[val_t]
            ae_p = np.vstack([np.sort(tt_p[:, [0, 1]], axis=1), np.sort(tt_p[:, [1, 2]], axis=1), np.sort(tt_p[:, [2, 0]], axis=1)])
            ek_p = (ae_p[:, 0].astype(np.int64) << 32) | ae_p[:, 1].astype(np.int64)
            uk_p, uc_p = np.unique(ek_p, return_counts=True)
            be_p = np.column_stack([uk_p[uc_p == 1] >> 32, uk_p[uc_p == 1] & 0xFFFFFFFF]).astype(np.int32)
            badj_p: dict[int, list[int]] = {}
            for ea, eb in be_p:
                badj_p.setdefault(int(ea), []).append(int(eb))
                badj_p.setdefault(int(eb), []).append(int(ea))
            vis_p = set()
            collar_comp_p = None
            best_zp = 1e9
            for st_v in badj_p:
                if st_v in vis_p:
                    continue
                comp_p, stk_p = [], [st_v]
                vis_p.add(st_v)
                while stk_p:
                    cv = stk_p.pop()
                    comp_p.append(cv)
                    for nb_v in badj_p[cv]:
                        if nb_v not in vis_p:
                            vis_p.add(nb_v)
                            stk_p.append(nb_v)
                if len(comp_p) == 26:
                    zm_p = float(phys_p[comp_p, 2].mean())
                    if zm_p < best_zp:
                        best_zp = zm_p
                        collar_comp_p = comp_p
            adj_p = [set() for _ in range(len(phys_p))]
            for ta, tb, tc in tt_p:
                adj_p[ta].update((tb, tc)); adj_p[tb].update((ta, tc)); adj_p[tc].update((ta, tb))
            r0_s = set(collar_comp_p) if collar_comp_p else set()
            r1_s = {nb for v in r0_s for nb in adj_p[v] if nb not in r0_s}
            r2_s = {nb for v in r1_s for nb in adj_p[v] if nb not in r0_s and nb not in r1_s}
            r3_s = {nb for v in r2_s for nb in adj_p[v] if nb not in r0_s and nb not in r1_s and nb not in r2_s}
            rblend_phys = np.zeros(len(phys_p), dtype=np.float64)
            for v in r0_s: rblend_phys[v] = 1.00
            for v in r1_s: rblend_phys[v] = 0.68
            for v in r2_s: rblend_phys[v] = 0.36
            for v in r3_s: rblend_phys[v] = 0.14
            rblend_ren = rblend_phys[weld_w]
            body_target_w3 = geom.get("body_collar_w3_mean", np.array([1.0, 0.0, 0.0], dtype=np.float64))

            # Unpack existing 3-bone weights `(Spine2=0, Neck=1, Head=2)` from stream
            cur_w3 = np.zeros((nv, 3), dtype=np.float64)
            w4_in = z_raw["weights4"]
            bi4_in = z_raw["bone_indices4"]
            for sl in range(4):
                for b_id in range(3):
                    m_sl = (bi4_in[:, sl] == b_id)
                    cur_w3[m_sl, b_id] += w4_in[m_sl, sl]
            cur_w3 /= np.maximum(cur_w3.sum(axis=1, keepdims=True), 1e-8)

            # Bethesda-Native 2-Bone `(Spine2, Head)` Cotangent-Harmonic Cervical Skinning (`w_neck = 0.000000`):
            #   - `anchor_cerv` is strictly the topological skull + full mandible mask (`source_face_anchor`, `rvc == -1`),
            #     guaranteeing `0.000000` shear on cheeks, ears, chin (`10005`), and jawline (`20237..9042`) under any head turn!
            #   - `w_neck = 0.000000` (matching Vanilla `FemaleHead`/`MaleHead` & `HighPolyHead`) makes the neck completely
            #     immune to Bethesda's internal unskinned `NPC Neck [Neck]` hinge rotations (such as Courier `IdleCarryBasket`)!
            bound_cerv = np.zeros(len(phys_p), dtype=bool)
            for v_c in r0_s:
                bound_cerv[int(v_c)] = True
            topo_face_anchor_ren = np.load(m3b.HEAD_NPZ)["source_face_anchor"].astype(bool)
            anchor_cerv = np.zeros(len(phys_p), dtype=bool)
            np.logical_or.at(anchor_cerv, weld_w, topo_face_anchor_ren)
            anchor_cerv &= ~bound_cerv
            free_cerv = np.flatnonzero(~(anchor_cerv | bound_cerv)).astype(np.int32)
            if len(free_cerv) > 0 and np.any(bound_cerv) and np.any(anchor_cerv):
                if geom.get("neck_head_weight_target") is not None:
                    w_head_p = np.clip(geom["neck_head_weight_target"][first_i_w].astype(np.float64), 0.0, 1.0)
                    w_head_p[bound_cerv] = 0.0
                    w_head_p[anchor_cerv] = 1.0
                else:
                    skin_rest = geom["skin_rest"][first_i_w].astype(np.float64)
                    tau_cerv_phys, _ = m3b.compute_cotangent_harmonic_neck_coord(
                        skin_rest, tt_p, anchor_cerv, bound_cerv, free_cerv
                    )
                    tp = np.clip(tau_cerv_phys, 0.0, 1.0)
                    w_head_p = np.power(tp * tp * (3.0 - 2.0 * tp), 0.78)
                    if geom.get("reference_gender"):
                        from equipment_anatomy import neck_head_weight
                        bind = sh_face["skin_to_bone"]["NPC Head [Head]"]
                        local = skin_rest @ bind[:3,:3].T + bind[:3,3]
                        reference_weight = neck_head_weight(local, tp, geom["reference_gender"])
                        w_head_p = .75*reference_weight + .25*w_head_p
                    w_head_p[bound_cerv] = 0.0
                    w_head_p[anchor_cerv] = 1.0
                    for _ in range(4):
                        wn_next = w_head_p.copy()
                        for fv in free_cerv:
                            nbs_f = list(adj_p[int(fv)])
                            if nbs_f:
                                wn_next[fv] = 0.50 * w_head_p[fv] + 0.50 * w_head_p[nbs_f].mean()
                        w_head_p = wn_next
                if geom.get("reference_gender"):
                    adjustment = geom.get("neck_weight_adjustment")
                    if adjustment is not None:
                        w_head_p[free_cerv] = np.clip(
                            w_head_p[free_cerv] + adjustment[first_i_w[free_cerv]], 0., 1.
                        )
                    # Project short, steep edge transitions locally. The two end
                    # rings are fixed; a free neighbor absorbs their full correction.
                    edges = np.unique(np.sort(np.vstack([tt_p[:,[0,1]],tt_p[:,[1,2]],tt_p[:,[2,0]]]),axis=1),axis=0)
                    movable = ~(bound_cerv | anchor_cerv)
                    for _ in range(32):
                        delta = w_head_p[edges[:,1]]-w_head_p[edges[:,0]]
                        steep = np.abs(delta)>.348
                        if not np.any(steep):
                            break
                        i,j = edges[steep].T
                        correction = (delta[steep]-np.clip(delta[steep],-.345,.345))/np.maximum(1,movable[i].astype(int)+movable[j])
                        changes = np.bincount(np.r_[i,j],np.r_[correction,-correction],minlength=len(w_head_p))
                        counts = np.bincount(np.r_[i,j],minlength=len(w_head_p))
                        w_head_p[movable] += (changes/np.maximum(counts,1))[movable]
                w_spn_f = (1.0 - w_head_p)[:, None] * body_target_w3[None, :]
                w3_phys = w_spn_f.copy()
                w3_phys[:, 2] += w_head_p
                w3_phys[bound_cerv] = body_target_w3[None, :]
                w3_phys[anchor_cerv] = np.array([[0.0, 0.0, 1.0]], dtype=np.float64)
                w3_phys /= np.maximum(w3_phys.sum(axis=1, keepdims=True), 1e-8)
                new_w3 = w3_phys[weld_w]
                rmask = np.ones(nv, dtype=bool)
            else:
                rmask = rblend_ren > 0.0
                new_w3 = cur_w3.copy()
                new_w3[rmask] = (1.0 - rblend_ren[rmask, None]) * cur_w3[rmask] + rblend_ren[rmask, None] * body_target_w3[None, :]
                new_w3[rmask] = np.clip(new_w3[rmask], 0.0, 1.0)
                new_w3[rmask] /= np.maximum(new_w3[rmask].sum(axis=1, keepdims=True), 1e-8)

            # Compile-time cervical skinning continuity & rigid mandible gate!
            assert float(np.max(np.abs(new_w3[topo_face_anchor_ren] - np.array([[0.0, 0.0, 1.0]])))) < 1e-5, (
                f"{dst_name}: skull/cheek/jaw anchor vertices violated 100% Head weight!"
            )
            _edges_chk = np.vstack([sh_face["tris"][:, [0, 1]], sh_face["tris"][:, [1, 2]], sh_face["tris"][:, [2, 0]]])
            _dw_all = np.max(np.abs(new_w3[_edges_chk[:, 0]] - new_w3[_edges_chk[:, 1]]), axis=1)
            assert float(np.percentile(_dw_all, 99.9)) < 0.25 and float(np.max(_dw_all)) < 0.36, (
                f"{dst_name} cervical skinning discontinuity: max={float(np.max(_dw_all)):.4f}, p99.9={float(np.percentile(_dw_all, 99.9)):.4f}"
            )

            l_inf = nif_layout(tmp_pos_nif)
            sp_blk = l_inf["blocks"][7]
            pat = sp_blk["offset"]
            _, dsize, stride, _ = struct.unpack_from("<IIIQ", raw_b, pat)
            vstream = np.frombuffer(raw_b, dtype=np.uint8, count=dsize, offset=pat + 20).reshape(nv, stride).copy()
            w4_full_f32 = np.zeros((nv, 4), dtype=np.float32)
            w4_full_f32[:, :3] = new_w3.astype(np.float32)
            bi4_full_u8 = np.tile(np.array([0, 1, 2, 0], dtype=np.uint8), (nv, 1))
            pure_spn_all = (new_w3[:, 1] < 1e-5) & (new_w3[:, 2] < 1e-5)
            bi4_full_u8[pure_spn_all] = 0
            if stride in (24, 28):
                vstream[:, 4:7] = np.rint(np.clip((N * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                vstream[:, 7] = np.rint(np.clip((T_u[:, 1] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                vstream[:, 8:11] = np.rint(np.clip((B_v * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                vstream[:, 11] = np.rint(np.clip((T_u[:, 2] * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8)
                skin_off = desc_r["attribute_offsets"][6]
                if skin_off + 12 <= stride:
                    w4_f16 = w4_full_f32.astype(np.float16)
                    vstream[:, skin_off : skin_off + 8] = w4_f16.view(np.uint8).reshape(-1, 8)
                    vstream[:, skin_off + 8 : skin_off + 12] = bi4_full_u8
                raw_b[pat + 20 : pat + 20 + dsize] = vstream.tobytes()
            tmp_pos_nif.write_bytes(bytes(raw_b))

            # Sync BOTH `NiSkinPartition` (unifying ALL partitions onto `nb=3, palette=(0, 1, 2)` + syncing `vw` & `bi` -> 0 out-of-bounds!)
            # AND `NiSkinData` per-bone vertex weight arrays to `new_w3`!
            sec_p = brh.split_sse_nif_sections(tmp_pos_nif)
            for bi_s, ti_s in enumerate(sec_p["block_type_indices"]):
                btype_s = sec_p["types"][ti_s]
                if btype_s == "NiSkinPartition":
                    sp_old = bytes(sec_p["payloads"][bi_s])
                    nparts_sp, dsize_sp, stride_sp, vdesc_sp = struct.unpack_from("<IIIQ", sp_old, 0)
                    out_sp = bytearray(sp_old[: 20 + dsize_sp])
                    off_sp = 20 + dsize_sp
                    for _pi in range(nparts_sp):
                        num_v_p, num_t_p, num_b_p, num_strips_p, num_wpv_p = struct.unpack_from("<5H", sp_old, off_sp)
                        off_sp += 10 + 2 * num_b_p
                        has_vmap_p = sp_old[off_sp]
                        vmap_len = 1 + (2 * num_v_p if has_vmap_p else 0)
                        vmap_slice = sp_old[off_sp : off_sp + vmap_len]
                        vmap_arr = np.frombuffer(sp_old, dtype="<u2", count=num_v_p, offset=off_sp + 1) if has_vmap_p else np.arange(num_v_p, dtype=np.uint16)
                        off_sp += vmap_len

                        has_vw_p = sp_old[off_sp]
                        vw_len = 1 + (4 * num_v_p * num_wpv_p if has_vw_p else 0)
                        off_sp += vw_len

                        strips_slice = sp_old[off_sp : off_sp + 2 * num_strips_p]
                        off_sp += 2 * num_strips_p

                        has_f_p = sp_old[off_sp]
                        f_len = 1 + (6 * num_t_p if has_f_p else 0)
                        f_slice = sp_old[off_sp : off_sp + f_len]
                        off_sp += f_len

                        has_bi_p = sp_old[off_sp]
                        bi_len = 1 + (num_v_p * num_wpv_p if has_bi_p else 0)
                        off_sp += bi_len

                        tail_len = 10 + 6 * num_t_p
                        tail_slice = sp_old[off_sp : off_sp + tail_len]
                        off_sp += tail_len

                        # Emit unified 3-bone palette `(0, 1, 2)` for EVERY partition!
                        out_sp.extend(struct.pack("<5H3H", num_v_p, num_t_p, 3, num_strips_p, num_wpv_p, 0, 1, 2))
                        out_sp.extend(vmap_slice)
                        out_sp.append(has_vw_p)
                        if has_vw_p:
                            out_sp.extend(w4_full_f32[vmap_arr, :num_wpv_p].astype("<f4").tobytes())
                        out_sp.extend(strips_slice)
                        out_sp.extend(f_slice)
                        out_sp.append(has_bi_p)
                        if has_bi_p:
                            out_sp.extend(bi4_full_u8[vmap_arr, :num_wpv_p].astype(np.uint8).tobytes())
                        out_sp.extend(tail_slice)
                    assert off_sp == len(sp_old), f"{dst_name} NiSkinPartition parse mismatch ({off_sp} vs {len(sp_old)})"
                    sec_p["payloads"][bi_s] = out_sp
                elif btype_s == "NiSkinData":
                    sd_old = bytes(sec_p["payloads"][bi_s])
                    nb_sd, has_vw_sd = struct.unpack_from("<IB", sd_old, 52)
                    if nb_sd == 3 and has_vw_sd:
                        out_sd = bytearray(sd_old[:57])
                        off_sd = 57
                        for b_idx in range(3):
                            hdr70 = bytearray(sd_old[off_sd : off_sd + 70])
                            old_nvw = struct.unpack_from("<H", hdr70, 68)[0]
                            off_sd += 70 + 6 * old_nvw
                            nz_idx = np.where(new_w3[:, b_idx] > 1e-5)[0].astype(np.uint16)
                            struct.pack_into("<H", hdr70, 68, len(nz_idx))
                            out_sd.extend(hdr70)
                            if len(nz_idx) > 0:
                                vw_arr = np.empty(len(nz_idx), dtype=[("v", "<u2"), ("w", "<f4")])
                                vw_arr["v"] = nz_idx
                                vw_arr["w"] = new_w3[nz_idx, b_idx].astype(np.float32)
                                out_sd.extend(vw_arr.tobytes())
                        sec_p["payloads"][bi_s] = out_sd
            tmp_pos_nif.write_bytes(
                brh.pack_sse_nif_from_sections(
                    sec_p["header_line_and_ver"], sec_p["exports"], sec_p["types"],
                    sec_p["block_type_indices"], sec_p["strings"], sec_p["groups"],
                    [bytes(p) for p in sec_p["payloads"]], sec_p["footer_roots"],
                )
            )

        tmp_mat_nif = out_mesh_dir / f"_{dst_name}_mat.nif"
        m1.patch_nif_materials(tmp_pos_nif, tmp_mat_nif, {src_name: mat_rule})
        sec = brh.split_sse_nif_sections(tmp_mat_nif)
        tmp_pos_nif.unlink(missing_ok=True)
        tmp_mat_nif.unlink(missing_ok=True)

        if src_name in {"DCF106_eyeshell", "DCF106_eyeEdge", "DCF106_cartilage", "DCF106_eyelashes"}:
            for bi, ti in enumerate(sec["block_type_indices"]):
                if sec["types"][ti] == "BSLightingShaderProperty":
                    blk = sec["payloads"][bi]
                    flags_offset = 16 + 4 * struct.unpack_from("<I", blk, 8)[0]
                    flags = struct.unpack_from("<I", blk, flags_offset)[0]
                    # A transparent lid strip or lash card must never project its triangle silhouette onto the eye.
                    struct.pack_into("<I", blk, flags_offset, flags & ~(1 << 9))

        # Match Vanilla `femalehead.nif` & 3BA/HIMBO body shader defaults on emitted `*_Face.nif`
        # (`kOwnEmit` + `kEnvmapLightFade`, black emissive with `emissiveMultiple = 1.0`, `textureClampMode = 3`)
        # so indirect ambient / CS / ENB lighting matches the receiving body identically without setting `kModelSpaceNormals`.
        if dst_name == f"{prefix}_Face":
            for bi, ti in enumerate(sec["block_type_indices"]):
                if sec["types"][ti] == "BSLightingShaderProperty":
                    blk = sec["payloads"][bi]
                    nex_s = struct.unpack_from("<I", blk, 8)[0]
                    off_s = 12 + 4 * nex_s + 4
                    sf1, sf2 = struct.unpack_from("<II", blk, off_s)
                    struct.pack_into("<II", blk, off_s, sf1 | 0x00400000, sf2 | 0x00008000)
                    struct.pack_into("<fI", blk, off_s + 40, 1.0, 3)

        # Soft, feathered, anti-glare `NiAlphaProperty = 0x12ED, thr = 6`, `sf2 = 0x00000010` (`Double_Sided, ZWrite=0`, Specular OFF!) on 3D Eyelashes!
        if dst_name == lash_shape_name:
            for bi, ti in enumerate(sec["block_type_indices"]):
                tname = sec["types"][ti]
                blk = sec["payloads"][bi]
                if tname == "BSLightingShaderProperty":
                    nex_s = struct.unpack_from("<I", blk, 8)[0]
                    off_s = 12 + 4 * nex_s + 4
                    sf1, _ = struct.unpack_from("<II", blk, off_s)
                    struct.pack_into("<II", blk, off_s, sf1 & ~0x00000001, 0x00000010)
                    struct.pack_into("<f", blk, off_s + 8 + 16 * 4, 0.02)
                    struct.pack_into("<2f", blk, off_s + 8 + 17 * 4, 0.0, 0.0)
                elif tname == "NiAlphaProperty":
                    nex_a = struct.unpack_from("<I", blk, 4)[0]
                    struct.pack_into("<HB", blk, 8 + 4 * nex_a + 4, 0x12ED, 6)

        sec["strings"][0] = f"{dst_name}_Root"
        sec["strings"][4] = dst_name
        out_nif = out_mesh_dir / f"{dst_name}.nif"
        out_nif.write_bytes(
            brh.pack_sse_nif_from_sections(
                sec["header_line_and_ver"], sec["exports"], sec["types"],
                sec["block_type_indices"], sec["strings"], sec["groups"],
                [bytes(p) for p in sec["payloads"]], sec["footer_roots"],
            )
        )
        m3b.patch_tri_positions_and_morph_scale(src_tri, out_mesh_dir / f"{dst_name}.tri", new_pos, morph_scale_ratio)

    upgrade_pack_core_tris_blink_and_expressions(out_mesh_dir, prefix, geom, lash_shape_name, oral_reference)
    return {"emitted_parts": [j[1] for j in part_jobs], "eye_reflect_centers": eye_ref_centers}



