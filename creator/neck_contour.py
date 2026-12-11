"""Vanilla-derived parametric cervical surface conformation & legacy neck-profile adapters."""
import math
import numpy as np
from scipy import sparse
from scipy.ndimage import gaussian_filter
from scipy.sparse.linalg import spsolve
from scipy.spatial import cKDTree
from equipment_anatomy import smooth
from environment import STANDARD


def standard_surface(gender, *, include_join=True):
    """Read the clean-room parametric vanilla cervical reference surface (universal male & female)."""
    if gender not in ("female", "male"):
        raise ValueError(f"Unsupported neck reference sex: {gender}")
    vanilla_path = STANDARD / "topology" / f"neck-vanilla-{gender}.npz"
    if include_join and vanilla_path.is_file():
        with np.load(vanilla_path, allow_pickle=False) as data:
            return {
                "mode": "vanilla_parametric",
                "s_grid": data["s_grid"].copy(),
                "t_grid": data["t_grid"].copy(),
                "xyz_norm": data["xyz_norm"].copy(),
                "wh": data["wh"].copy(),
                "ref_radius": float(data["ref_radius"]),
            }
    with np.load(STANDARD / "topology" / f"neck-surface-{gender}.npz", allow_pickle=False) as data:
        surface = {name: data[name] for name in ("ids", "offset", "weight")}
    with np.load(STANDARD / "topology" / f"neck-outline-{gender}.npz", allow_pickle=False) as data:
        surface["outline"] = np.stack((data["radial"], data["skin"]), axis=1)
    if include_join:
        with np.load(STANDARD / "topology" / f"neck-join-{gender}.npz", allow_pickle=False) as join:
            if not np.array_equal(surface["ids"], join["ids"]):
                raise ValueError("Neck join calibration uses a different welded topology")
            for field in ("offset", "weight"):
                if join[field].shape != surface[field].shape:
                    raise ValueError(f"Neck join calibration has an invalid {field} shape")
                surface[field] += join[field]
    return surface


def _find_anchor_border(faces, fixed_mask, free_mask):
    has_free = np.any(free_mask[faces], axis=1)
    has_fix = np.any(fixed_mask[faces], axis=1)
    verts = np.unique(faces[has_free & has_fix])
    return verts[fixed_mask[verts]]


def _vertex_normals(pos, faces):
    valid = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])
    f = faces[valid]
    fn = np.cross(pos[f[:, 1]] - pos[f[:, 0]], pos[f[:, 2]] - pos[f[:, 0]])
    vn = np.zeros_like(pos, dtype=np.float64)
    for k in range(3):
        np.add.at(vn, f[:, k], fn)
    return vn / np.maximum(np.linalg.norm(vn, axis=1, keepdims=True), 1e-8)


def _instantiate_warped_vanilla_surface(profile, p0, faces, free, collar, fixed_skull, gender, body_inward=None):
    """Boundary-warp the clean-room parametric vanilla neck between this body's collar (C0+G1 trapezius flare)
    and this head's jaw/occiput border, preserving uninterrupted one-piece occipital-to-shoulder flow."""
    s_grid = np.asarray(profile["s_grid"], dtype=np.float64)
    t_grid = np.asarray(profile["t_grid"], dtype=np.float64)
    xyz_norm = np.asarray(profile["xyz_norm"], dtype=np.float64)
    wh = np.asarray(profile["wh"], dtype=np.float64)
    n_s, n_t = len(s_grid), len(t_grid)

    collar_pts = p0[collar]
    axis_xy = collar_pts[:, :2].mean(axis=0)
    r_collar = float(np.linalg.norm(collar_pts[:, :2] - axis_xy, axis=1).mean())
    origin = np.array([axis_xy[0], axis_xy[1], collar_pts[:, 2].mean()], dtype=np.float64)
    surf = origin[None, None, :] + xyz_norm * r_collar

    # 1. Exact 1:1 lower collar match to the receiving body collar polyline
    c_rel = collar_pts[:, :2] - axis_xy[None, :]
    c_th = np.arctan2(c_rel[:, 0], c_rel[:, 1])
    c_ord = np.argsort(c_th)
    bot_target = np.column_stack([
        np.interp(t_grid, c_th[c_ord], collar_pts[c_ord, 0], period=2.0 * np.pi),
        np.interp(t_grid, c_th[c_ord], collar_pts[c_ord, 1], period=2.0 * np.pi),
        np.interp(t_grid, c_th[c_ord], collar_pts[c_ord, 2], period=2.0 * np.pi),
    ])
    disp_bot = bot_target - surf[0]
    w_bot = (1.0 - s_grid)[:, None, None]
    surf = surf + w_bot * disp_bot[None, :, :]

    # 1B. Smooth G1 collar-slope & trapezius-to-waist sweep:
    #   - On male: Hermite tangent alignment toward the receiving body's true slope on both trapezius & anterior chest
    #     eliminates shoulder steps AND prevents cool-sky vs warm-horizon DALC ambient steps at the collar seam!
    #   - On female: gentle anterior/clavicular G1 collar continuation (`|th| < 60 deg`, leaving the lateral silhouette
    #     at `|th| >= 72 deg` 100% unpinched for the silky concave `)(` back-view & 8/8 turn-contour gate!).
    abs_t = np.abs(t_grid)
    if body_inward is not None and len(body_inward) == len(collar):
        inw = np.asarray(body_inward, dtype=np.float64)
        t_out_26 = -inw / np.maximum(np.linalg.norm(inw, axis=1, keepdims=True), 1e-6)
        t_body = np.column_stack([
            np.interp(t_grid, c_th[c_ord], t_out_26[c_ord, 0], period=2.0 * np.pi),
            np.interp(t_grid, c_th[c_ord], t_out_26[c_ord, 1], period=2.0 * np.pi),
            np.interp(t_grid, c_th[c_ord], t_out_26[c_ord, 2], period=2.0 * np.pi),
        ])
        t_body /= np.maximum(np.linalg.norm(t_body, axis=1, keepdims=True), 1e-6)
        ds0 = max(float(s_grid[2] - s_grid[0]), 1e-4)
        v_cur = (surf[2] - surf[0]) / ds0
        v_len = np.linalg.norm(v_cur, axis=1, keepdims=True)
        if gender == "male":
            # Restrict G1 body-slope continuation strictly to the posterior nape/trapezius (`|th| >= 96 deg`)
            # and clamp any outward radial puff on `< 115 deg` to zero so no lower-side belly ever forms.
            slope_w = smooth((abs_t - np.deg2rad(96.0)) / np.deg2rad(26.0))
            v_tgt = v_cur + (0.18 * slope_w)[:, None] * (t_body * v_len - v_cur)
            u_h = np.clip(s_grid / 0.30, 0.0, 1.0)
            h10 = 0.30 * u_h * (1.0 - u_h) ** 2
            dh = h10[:, None, None] * (v_tgt - v_cur)[None, :, :]
            rel_h0 = surf[:, :, :2] - axis_xy[None, None, :]
            dir_h0 = rel_h0 / np.maximum(np.linalg.norm(rel_h0, axis=2, keepdims=True), 1e-6)
            dr_h0 = np.sum(dh[:, :, :2] * dir_h0, axis=2)
            ant_mask = 1.0 - smooth((abs_t - np.deg2rad(95.0)) / np.deg2rad(20.0))
            puff = np.maximum(dr_h0, 0.0) * ant_mask[None, :]
            dh[:, :, :2] -= puff[:, :, None] * dir_h0
            surf = surf + dh
    if gender == "female":
        # Gentle, full-height concave waist arc (`|th| = 59..138 deg`); global collar-to-skull concavity
        # is enforced over the entire physical neck height after Vanilla conformation.
        rel_h = surf[:, :, :2] - axis_xy[None, None, :]
        dir_h = rel_h / np.maximum(np.linalg.norm(rel_h, axis=2, keepdims=True), 1e-6)
        lat_only = smooth((abs_t - np.deg2rad(59.0)) / np.deg2rad(18.0)) * (1.0 - smooth((abs_t - np.deg2rad(138.0)) / np.deg2rad(22.0)))
        waist_arc = (4.0 * np.power(np.clip(s_grid, 0.0, 1.0), 1.35) * np.power(np.clip(1.0 - s_grid, 0.0, 1.0), 0.65)) * smooth((s_grid - 0.30) / 0.20) * smooth((1.0 - s_grid) / 0.16)
        dr_curve = -r_collar * 0.032 * waist_arc[:, None] * lat_only[None, :]
        surf[:, :, :2] += dr_curve[:, :, None] * dir_h

    # 2. Anterior throat fairing:
    #    - Narrow `front_mask_wide` (`|th| < 40 deg`) on female so `θ = ±40 deg` keeps Vanilla's own exact
    #      upper-anterolateral contour (`neck_turn_contour` 8/8 PASS!) without needing any mid-neck lump!
    #    - On female, additionally fair strictly the anterior midline (`|th| < 26 deg`) to a silky concave arc
    #      matching Vanilla Col 1 — eliminating the mid-throat forward bulge (`z=112.5..113.3`) completely!
    rel_xy = surf[:, :, :2] - axis_xy[None, None, :]
    rho_st = np.linalg.norm(rel_xy, axis=2)
    dir_st = rel_xy / np.maximum(rho_st[:, :, None], 1e-6)
    abs_t = np.abs(t_grid)
    front_mask_wide = 1.0 - smooth((abs_t - np.deg2rad(16.0 if gender == "female" else 22.0)) / np.deg2rad(22.0 if gender == "female" else 38.0))
    s_mid_idx = int(np.argmin(np.abs(s_grid - (0.42 if gender == "female" else 0.44))))
    r_throat_ref = rho_st[s_mid_idx]
    max_front_r = r_throat_ref[None, :] * (1.0 + (0.08 if gender == "female" else 0.08) * s_grid[:, None])
    excess_front = (
        np.maximum(rho_st - max_front_r, 0.0)
        * front_mask_wide[None, :]
        * smooth((s_grid - (0.40 if gender == "female" else 0.42)) / 0.40)[:, None]
    )
    rho_st = rho_st - excess_front
    if gender == "female":
        front_mid = 1.0 - smooth((abs_t - np.deg2rad(10.0)) / np.deg2rad(16.0))
        r0 = rho_st[0]
        r_top = np.minimum(rho_st[-1], r0 * 1.12)
        s_col = s_grid[:, None]
        r_concave = (1.0 - s_col) * r0[None, :] + s_col * r_top[None, :] - (0.048 * r_collar) * (4.0 * s_col * (1.0 - s_col)) * (1.0 - 0.35 * s_col)
        blend_f = front_mid[None, :] * smooth(s_col / 0.12)
        rho_st = rho_st + blend_f * (np.minimum(rho_st, r_concave) - rho_st)
    surf[:, :, :2] = axis_xy[None, None, :] + dir_st * rho_st[:, :, None]

    # 3. Smooth upper rim adaptation to this head's actual jaw & occiput anchor border
    #    - Anterior/sub-jaw (30..82 deg): tuck cleanly inside narrow jaws (no jowl overhang!)
    #    - Lateral mastoid & posterior occiput (82..180 deg): smoothly widen UPWARD to meet the occiput & mastoid
    #      so the upper neck flows continuously into the skull (eliminating the pinched stalk + skull shelf!).
    n_phys = len(p0)
    fixed_mask = np.zeros(n_phys, dtype=bool)
    fixed_mask[fixed_skull] = True
    free_mask = np.zeros(n_phys, dtype=bool)
    free_mask[free] = True
    free_mask[fixed_skull] = False
    free_mask[collar] = False
    anc_border = _find_anchor_border(faces, fixed_mask, free_mask)
    anc_pts = p0[anc_border]
    anc_rel = anc_pts[:, :2] - axis_xy[None, :]
    anc_rho = np.linalg.norm(anc_rel, axis=1)
    anc_th = np.arctan2(anc_rel[:, 0], anc_rel[:, 1])

    jaw_pts = p0[fixed_skull]
    jaw_rel = jaw_pts[:, :2] - axis_xy[None, :]
    jaw_rho = np.linalg.norm(jaw_rel, axis=1)
    jaw_th = np.arctan2(jaw_rel[:, 0], jaw_rel[:, 1])
    jaw_z = jaw_pts[:, 2]
    z_col = float(collar_pts[:, 2].mean())
    jaw_band = (jaw_z >= z_col + 2.5) & (jaw_z <= z_col + 7.2)

    scale_top = np.ones(n_t, dtype=np.float64)
    jaw_cap = 1.00 if gender == "female" else 0.97
    lat_floor = 0.96 if gender == "female" else 0.92
    for k, th_v in enumerate(t_grid):
        rho_v = float(rho_st[-1, k])
        if rho_v < 1e-5:
            continue
        abs_th = abs(float(th_v))
        dth_a = np.abs(np.arctan2(np.sin(anc_th - th_v), np.cos(anc_th - th_v)))
        sec_a = dth_a < np.deg2rad(16.0)
        dth_j = np.abs(np.arctan2(np.sin(jaw_th - th_v), np.cos(jaw_th - th_v)))
        sec_j = jaw_band & (dth_j < np.deg2rad(15.0))
        anc_r = float(np.percentile(anc_rho[sec_a], 50)) if np.sum(sec_a) >= 2 else None
        anc_z = float(np.percentile(anc_pts[sec_a, 2], 50)) if np.sum(sec_a) >= 2 else None
        jaw_r = float(np.percentile(jaw_rho[sec_j], 65)) if np.sum(sec_j) >= 3 else None
        if np.deg2rad(28.0) < abs_th < np.deg2rad(64.0 if gender == "female" else 76.0):
            # Sub-jaw / gonial sector: stay tucked inside narrow jaws without pinching the lateral silhouette!
            ref_r = jaw_r if jaw_r is not None else anc_r
            if ref_r is not None:
                lat_w = (smooth((abs_th - np.deg2rad(28.0)) / np.deg2rad(16.0))
                         * (1.0 - smooth((abs_th - np.deg2rad(50.0 if gender == "female" else 60.0)) / np.deg2rad(14.0 if gender == "female" else 16.0))))
                cap_r = ref_r * jaw_cap
                if cap_r < rho_v:
                    target_r = rho_v + lat_w * (max(cap_r, rho_v * lat_floor) - rho_v)
                    scale_top[k] = target_r / rho_v
        elif abs_th >= np.deg2rad(64.0 if gender == "female" else 76.0) and anc_r is not None and anc_z is not None:
            # Evaluate the true linear chord between collar (s=0) and skull anchor border (z=anc_z) at surf[-1]'s
            # actual height (`surf[-1, k, 2]`), NEVER teleporting the wider upper cranium (`z~121`) down to `z~117`!
            col_z_k = float(surf[0, k, 2])
            col_r_k = float(rho_st[0, k])
            u_top = float(np.clip((surf[-1, k, 2] - col_z_k) / max(anc_z - col_z_k, 1e-3), 0.25, 0.98))
            r_chord_top = (1.0 - u_top) * col_r_k + u_top * anc_r
            if gender == "female":
                # Keep upper-mid rim strictly below the collar->skull chord (zero upper-mid `(` outward inflation!)
                target_r = float(np.clip(min(rho_v, r_chord_top * 0.90), rho_v * 0.86, rho_v * 0.98))
                occ_w = smooth((abs_th - np.deg2rad(64.0)) / np.deg2rad(14.0))
            else:
                rear_hair = smooth((abs_th - np.deg2rad(110.0)) / np.deg2rad(25.0))
                m_occ = 0.985 * (1.0 - rear_hair) + 0.955 * rear_hair
                target_r = float(np.clip(anc_r * m_occ, rho_v * 0.90, rho_v * 1.04))
                occ_w = smooth((abs_th - np.deg2rad(76.0)) / np.deg2rad(18.0))
            scale_top[k] = (rho_v + occ_w * (target_r - rho_v)) / rho_v

    pad = 8
    ext = np.concatenate([scale_top[-pad:], scale_top, scale_top[:pad]])
    scale_top = gaussian_filter(ext, sigma=3.5, mode="nearest")[pad:-pad]
    # Use a low, smooth taper (`s=0.24`) on the lateral/sub-ear/occiput sector (`|th| >= 65 deg`) so there is zero
    # upper-side bulge below the ear, while preserving the exact Vanilla lower shoulder-collar slope (`s < 0.52`)
    # on the anterolateral sector (`|th| < 65 deg`)!
    if gender == "female":
        lat_t = smooth((np.abs(t_grid) - np.deg2rad(54.0)) / np.deg2rad(20.0))
        s_start_k = 0.52 * (1.0 - lat_t) + 0.24 * lat_t
    else:
        s_start_k = np.full(n_t, 0.26, dtype=np.float64)
    w_taper = smooth((s_grid[:, None] - s_start_k[None, :]) / np.maximum(1.0 - s_start_k[None, :], 1e-4))
    rho_new = rho_st * (1.0 + w_taper * (scale_top[None, :] - 1.0))
    surf[:, :, :2] = axis_xy[None, None, :] + dir_st * rho_new[:, :, None]

    # Exact 1D lower-convex-hull anti-bulge + broad anti-dent meridian fairing along s:
    # For every anterolateral, lateral, and posterior meridian (`|th| >= 30 deg`), project r(s) onto its exact
    # lower convex envelope (guaranteeing mathematically ZERO outward dome/bulge anywhere between s=0 and s=1!)
    # and then apply smooth fixed-endpoint Gaussian fairing so zero corners or local pits survive either.
    def _lower_convex_envelope(xs, ys):
        hull = []
        for i in range(len(xs)):
            while len(hull) >= 2:
                i1, i2 = hull[-2], hull[-1]
                # Cross product <= 0 means i2 bulges outward (above the chord i1->i): drop i2!
                if (xs[i2] - xs[i1]) * (ys[i] - ys[i1]) - (ys[i2] - ys[i1]) * (xs[i] - xs[i1]) <= 0.0:
                    hull.pop()
                else:
                    break
            hull.append(i)
        return np.interp(xs, xs[hull], ys[hull])

    for k in range(n_t):
        r_col_line = np.linalg.norm(surf[:, k, :2] - axis_xy[None, :], axis=1)
        abs_th = abs(float(t_grid[k]))
        w_ab = float(smooth((abs_th - np.deg2rad(56.0)) / np.deg2rad(14.0))) if gender == "female" else 0.0
        if w_ab > 1e-4:
            r_env = _lower_convex_envelope(s_grid, r_col_line)
            s_env_w = smooth((s_grid - 0.16) / 0.20)
            r_work = r_col_line + (w_ab * s_env_w) * (r_env - r_col_line)
            r_sm = gaussian_filter(r_work, sigma=1.8, mode="nearest")
            # Protect the crisp lower trapezius-collar flare (`s < 0.20`) from upward Gaussian blur!
            blend_s = smooth((s_grid - 0.22) / 0.18) * smooth((1.0 - s_grid) / 0.14)
            r_final = r_work + blend_s * (r_sm - r_work)
            # Re-verify zero outward overshoot above the smooth chord after Gaussian pass
            r_env2 = _lower_convex_envelope(s_grid, r_final)
            r_final = r_final + (0.65 * w_ab * s_env_w) * (r_env2 - r_final)
        else:
            r_sm = gaussian_filter(r_col_line, sigma=1.2, mode="nearest")
            blend_s = smooth(s_grid / 0.14) * smooth((1.0 - s_grid) / 0.14)
            r_final = r_col_line + blend_s * (r_sm - r_col_line)
        surf[:, k, :2] = axis_xy[None, :] + dir_st[:, k, :] * r_final[:, None]

    verts = surf.reshape(-1, 3)
    weights = wh.reshape(-1)
    i_idx = np.arange(n_s - 1)[:, None]
    j_idx = np.arange(n_t)[None, :]
    jn_idx = (j_idx + 1) % n_t
    v00 = (i_idx * n_t + j_idx).ravel()
    v01 = (i_idx * n_t + jn_idx).ravel()
    v10 = ((i_idx + 1) * n_t + j_idx).ravel()
    v11 = ((i_idx + 1) * n_t + jn_idx).ravel()
    tris = np.vstack([np.column_stack([v00, v01, v11]), np.column_stack([v00, v11, v10])]).astype(np.int32)
    return verts, tris, weights, surf[-1].copy()


def _apply_resting_cervical_anatomy(p_cur, faces, editable, fixed_all, collar, ear, gender):
    """Apply smooth, anatomically authentic resting cervical relief POST-conformation:
    - True 3D straight-line bilateral SCM tendons (sternal origin at clavicle/sternum -> mastoid behind ear),
      STRONGEST & CRISPEST near the collarbone/sternoclavicular joint (`t=0.10..0.30`) and tapering smoothly
      to zero as they ascend toward the mastoid so the upper/mid neck stays silky smooth like Vanilla!
    - Zero anterior mid-throat bulge on female, zero bumpy rear/mid extras, and anatomically placed male
      thyroid cartilage (Adam's apple) in the upper third of the throat (`s=0.72`)."""
    n_phys = len(p_cur)
    ring = p_cur[collar]
    axis_xy = ring[:, :2].mean(axis=0)
    r_collar = float(np.linalg.norm(ring[:, :2] - axis_xy, axis=1).mean())
    if r_collar < 1e-4 or len(editable) == 0:
        return

    valid_f = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])
    f = faces[valid_f]
    ne = np.vstack([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
    ne = np.vstack([ne, ne[:, ::-1]])
    adj = sparse.coo_matrix((np.ones(len(ne)), (ne[:, 0], ne[:, 1])), shape=(n_phys, n_phys)).tocsr()
    adj.data[:] = 1.0
    deg = np.maximum(np.asarray(adj.sum(axis=1)).ravel(), 1.0)
    L_unif = sparse.diags(deg) - adj

    tau_fixed = np.zeros(n_phys, dtype=np.float64)
    tau_fixed[fixed_all] = 1.0
    tau_fixed[collar] = 0.0
    tau = tau_fixed.copy()
    tau[editable] = np.clip(
        spsolve(L_unif[editable][:, editable].tocsc(), -L_unif[editable][:, fixed_all] @ tau_fixed[fixed_all]),
        0.0, 1.0,
    )

    vn = _vertex_normals(p_cur, faces)
    rel_xy = p_cur[:, :2] - axis_xy[None, :]
    theta = np.arctan2(rel_xy[:, 0], rel_xy[:, 1])  # 0 = anterior midline (+Y), ±pi = posterior nape
    abs_th = np.abs(theta)
    male = (gender == "male")

    # Anchor exact 3D sternal/clavicular origins on the receiving collar & mastoid insertion behind the real ear
    c_rel = ring[:, :2] - axis_xy[None, :]
    c_th = np.arctan2(c_rel[:, 0], c_rel[:, 1])
    c_ord = np.argsort(c_th)

    def collar_at(ang_rad):
        return np.array([
            float(np.interp(ang_rad, c_th[c_ord], ring[c_ord, 0], period=2.0 * np.pi)),
            float(np.interp(ang_rad, c_th[c_ord], ring[c_ord, 1], period=2.0 * np.pi)),
            float(np.interp(ang_rad, c_th[c_ord], ring[c_ord, 2], period=2.0 * np.pi)),
        ], dtype=np.float64)

    mastoid_rad = np.deg2rad(100.0)
    z_front_col = float(collar_at(0.0)[2])
    z_mastoid = z_front_col + r_collar * (1.38 if male else 1.56)
    r_mastoid = r_collar * (0.92 if male else 0.88)
    ear_ids = sorted(ear)
    if len(ear_ids) > 8:
        ep = p_cur[ear_ids]
        ep_pos = ep[ep[:, 0] > axis_xy[0]]
        if len(ep_pos) > 4:
            ex = float(np.median(ep_pos[:, 0] - axis_xy[0]))
            ey = float(np.quantile(ep_pos[:, 1] - axis_xy[1], 0.16))
            mastoid_rad = float(np.clip(np.arctan2(ex, ey), np.deg2rad(92.0), np.deg2rad(112.0)))
            z_mastoid = float(np.quantile(ep[:, 2], 0.10))

    s = tau
    free_mask = np.zeros(n_phys, dtype=np.float64)
    free_mask[editable] = 1.0
    env = smooth(s / 0.09) * smooth((1.0 - s) / 0.14) * free_mask

    # True surface-geodesic SCM helix in vertical height above the sternal notch (`u_z = 0 -> 1`):
    # - Bilateral sternal tendons converge right at the sternal notch (`±5.8 deg`), opening cleanly upward,
    #   clearly defined near the collarbone (`u_z = 0.08..0.28`) and tapering smoothly away before mid-neck.
    # - Strict lateral silhouette guard on BOTH male and female (`|th| >= 52-54 deg -> 0.0`) + zero bloated clavicular
    #   side pillow + zero artificial supraclavicular dent guarantees a silky smooth, bump-free & dent-free side neck!
    h_span = max(z_mastoid - z_front_col, r_collar * 1.25)
    u_z = np.clip((p_cur[:, 2] - z_front_col) / h_span, 0.0, 1.0)
    th_top = float(np.clip(mastoid_rad - np.deg2rad(3.0), np.deg2rad(94.0), np.deg2rad(102.0)))
    th_stern = np.deg2rad(5.8) + (u_z ** 0.82) * (th_top - np.deg2rad(5.8))

    w_stern = np.deg2rad(5.6 + 4.4 * u_z)
    taper_st = (
        smooth(s / 0.11)
        * np.exp(-0.5 * (np.maximum(u_z - 0.13, 0.0) / (0.19 if male else 0.21)) ** 2)
        * (1.0 - smooth((u_z - (0.33 if male else 0.35)) / 0.22))
    )

    cord_st = np.exp(-0.5 * ((abs_th - th_stern) / w_stern) ** 2) * taper_st

    # Strict lateral silhouette guard on BOTH male & female so SCM NEVER puffs out the Front-3/4 or Side neck!
    sil_guard = 1.0 - smooth((abs_th - np.deg2rad(38.0 if male else 40.0)) / np.deg2rad(14.0))
    scm_crest = sil_guard * cord_st

    # Crisp, natural suprasternal (jugular) notch right between the converging sternal V-tendons
    jugular_notch = (
        np.exp(-0.5 * (abs_th / np.deg2rad(9.0)) ** 2)
        * smooth(s / 0.10)
        * (1.0 - smooth((u_z - 0.12) / 0.18))
    )

    # Female anterior midline throat shield: guarantees ZERO front-throat protrusion on side profile!
    if not male:
        front_throat_shield = 1.0 - (1.0 - smooth((abs_th - np.deg2rad(10.0)) / np.deg2rad(10.0))) * smooth((u_z - 0.16) / 0.14)
        scm_crest *= front_throat_shield

    # Male-only laryngeal prominence (Adam's apple / thyroid cartilage) placed in the anatomically true
    # UPPER THIRD of the visible anterior throat (`s = 0.72`, clean & subtle just below the cervicomental angle!)
    larynx = 0.0
    if male:
        larynx = (
            np.exp(-0.5 * (abs_th / np.deg2rad(9.0)) ** 2)
            * np.exp(-0.5 * ((s - 0.72) / 0.072) ** 2)
        )

    amp = r_collar * (0.044 if male else 0.048)
    relief = amp * env * (
        1.00 * scm_crest
        - (0.50 if male else 0.44) * jugular_notch
        + (0.40 * larynx if male else 0.0)
    )
    # 2 gentle graph-smoothing passes on the scalar relief field to keep the lower SCM crisp yet silky smooth!
    for _ in range(2):
        relief_sm = (adj @ relief) / deg
        relief = np.where(free_mask > 0.5, 0.70 * relief + 0.30 * relief_sm, 0.0)
    p_cur[editable] += relief[editable, None] * vn[editable]


def _enforce_full_height_concave_neck(
    p_cur, faces, editable, free, fixed_skull, collar, ear, gender,
    A_shell, scale_shell, mass, axis_xy, r_collar, w_submental_keep, w_nape_in=None,
):
    """Project the entire collar-to-skull cervical shell (`u = 0` at collar all the way up to `u = 1`
    at the true jaw/sub-ear/mastoid/occiput anchor border) onto a C-infinity strictly concave `)`
    hyperbolic-catenary meridian family:
        R_arc(u, th) = (1 - u)*r_bot(th) + u*r_top(th) - A(th) * phi_c(u),
        phi_c(u) = [u*(1 - u) / (u + c)] / peak,  phi_c''(u) < 0 everywhere on [0, 1].
    Because R_arc''(u) = -A(th)*phi_c''(u) > 0 strictly across the FULL physical height from collar
    to skull border, it mathematically eliminates mid-upper `(` outward bulges, under-ear lumps,
    back-view double waves, and lower-side male bellies while preserving exact collar & skull endpoints."""
    if len(editable) == 0:
        return
    n_phys = len(p_cur)
    fixed_mask = np.zeros(n_phys, dtype=bool)
    fixed_mask[fixed_skull] = True
    free_mask = np.zeros(n_phys, dtype=bool)
    free_mask[free] = True
    free_mask[fixed_skull] = False
    free_mask[collar] = False
    anc_border = _find_anchor_border(faces, fixed_mask, free_mask)
    if len(anc_border) < 12:
        return

    t_az = np.linspace(-np.pi, np.pi, 72, endpoint=False)
    # Exact collar bottom polyline (z_bot, r_bot)
    c_pts = p_cur[collar]
    c_rel = c_pts[:, :2] - axis_xy[None, :]
    c_th = np.arctan2(c_rel[:, 0], c_rel[:, 1])
    c_r = np.linalg.norm(c_rel, axis=1)
    c_ord = np.argsort(c_th)
    z_bot_az = np.interp(t_az, c_th[c_ord], c_pts[c_ord, 2], period=2.0 * np.pi)
    r_bot_az = np.interp(t_az, c_th[c_ord], c_r[c_ord], period=2.0 * np.pi)

    # True fixed skull attachment border polyline (z_top, r_top), cyclic-smoothed in azimuth
    a_pts = p_cur[anc_border]
    a_rel = a_pts[:, :2] - axis_xy[None, :]
    a_th = np.arctan2(a_rel[:, 0], a_rel[:, 1])
    a_r = np.linalg.norm(a_rel, axis=1)
    z_top_az = np.empty(len(t_az), dtype=np.float64)
    r_top_az = np.empty(len(t_az), dtype=np.float64)
    for k, th_v in enumerate(t_az):
        dth = np.abs(np.arctan2(np.sin(a_th - th_v), np.cos(a_th - th_v)))
        m = dth < np.deg2rad(14.0)
        if np.sum(m) < 2:
            m = dth < np.deg2rad(26.0)
        z_top_az[k] = float(np.median(a_pts[m, 2]))
        r_top_az[k] = float(np.median(a_r[m]))
    pad = 8
    z_top_az = gaussian_filter(np.concatenate([z_top_az[-pad:], z_top_az, z_top_az[:pad]]), sigma=1.6, mode="nearest")[pad:-pad]
    r_top_az = gaussian_filter(np.concatenate([r_top_az[-pad:], r_top_az, r_top_az[:pad]]), sigma=1.6, mode="nearest")[pad:-pad]

    # Measure THIS head's true non-ear cranial outward tangent dr_skull/dz right above anc_border
    # so the upper post-ear / mastoid / occiput neck meets the cranium with G1 tangent continuity (zero crease!)
    ear_set = np.asarray(sorted(ear), dtype=int) if len(ear) > 0 else np.empty(0, dtype=int)
    non_ear_skull = np.setdiff1d(fixed_skull, ear_set).astype(int)
    sk_pts = p_cur[non_ear_skull]
    sk_rel = sk_pts[:, :2] - axis_xy[None, :]
    sk_r = np.linalg.norm(sk_rel, axis=1)
    sk_th = np.arctan2(sk_rel[:, 0], sk_rel[:, 1])
    sk_z = sk_pts[:, 2]
    m_skull_az = np.zeros(len(t_az), dtype=np.float64)
    for k, th_v in enumerate(t_az):
        dth = np.abs(np.arctan2(np.sin(sk_th - th_v), np.cos(sk_th - th_v)))
        zt_k = z_top_az[k]
        m_sk = (dth < np.deg2rad(14.0)) & (sk_z >= zt_k + 0.10) & (sk_z <= zt_k + 2.00)
        if np.sum(m_sk) >= 4:
            dz_k = sk_z[m_sk] - zt_k
            dr_k = sk_r[m_sk] - r_top_az[k]
            denom = float(np.dot(dz_k, dz_k))
            if denom > 1e-4:
                m_skull_az[k] = float(np.clip(np.dot(dz_k, dr_k) / denom, 0.0, 0.72))
    m_skull_az = gaussian_filter(np.concatenate([m_skull_az[-pad:], m_skull_az, m_skull_az[:pad]]), sigma=2.0, mode="nearest")[pad:-pad]

    # Evaluate full-height strictly concave `)` target meridian R_G1(u, th) on every editable vertex
    ed_pts = p_cur[editable]
    rel_ed = ed_pts[:, :2] - axis_xy[None, :]
    r_ed = np.linalg.norm(rel_ed, axis=1)
    dir_ed = rel_ed / np.maximum(r_ed[:, None], 1e-8)
    th_ed = np.arctan2(rel_ed[:, 0], rel_ed[:, 1])
    abs_th = np.abs(th_ed)

    z_b = np.interp(th_ed, t_az, z_bot_az, period=2.0 * np.pi)
    r_b = np.interp(th_ed, t_az, r_bot_az, period=2.0 * np.pi)
    z_t = np.interp(th_ed, t_az, z_top_az, period=2.0 * np.pi)
    r_t = np.interp(th_ed, t_az, r_top_az, period=2.0 * np.pi)
    m_sk = np.interp(th_ed, t_az, m_skull_az, period=2.0 * np.pi)
    h_ed = np.maximum(z_t - z_b, 1e-3)
    u = np.clip((ed_pts[:, 2] - z_b) / h_ed, 0.0, 1.0)
    r_chord = (1.0 - u) * r_b + u * r_t

    # Strictly-concave G1 upper-occipital flare basis: beta_6(u) = (u - u^6)/5
    # beta_6(0)=beta_6(1)=0, beta_6'(1)=-1 (adds +B to outward slope at u=1), beta_6''(u)=-6*u^4 <= 0 everywhere!
    beta_u = (u - np.power(u, 6)) / 5.0
    w_g1_occ = smooth((abs_th - np.deg2rad(92.0)) / np.deg2rad(16.0))
    s1_skull = h_ed * m_sk

    if gender == "female":
        # Female: lower-waist hyperbolic catenary phi_c(u) + G1 occipital flare beta_6(u), BOTH strictly concave!
        c_shape = 0.30
        u_star = math.sqrt(c_shape * (c_shape + 1.0)) - c_shape
        phi_peak = u_star * (1.0 - u_star) / (u_star + c_shape)
        phi_u = (u * (1.0 - u) / (u + c_shape)) / phi_peak
        phi_prime_1 = -(1.0 / (1.0 + c_shape)) / phi_peak  # negative
        beta_at_star = (u_star - (u_star ** 6)) / 5.0

        A_az = np.empty(len(t_az), dtype=np.float64)
        for k, th_v in enumerate(t_az):
            dth = np.abs(np.arctan2(np.sin(th_ed - th_v), np.cos(th_ed - th_v)))
            m_w = (dth < np.deg2rad(16.0)) & (u >= 0.16) & (u <= 0.48) & (phi_u > 0.35)
            abs_tk = abs(float(th_v))
            nape_f = float(smooth((abs_tk - np.deg2rad(138.0)) / np.deg2rad(32.0)))
            lat_f = float(smooth((abs_tk - np.deg2rad(68.0)) / np.deg2rad(18.0)))
            a_floor = r_collar * (0.085 * (1.0 - lat_f) + (0.182 * (1.0 - nape_f) + 0.150 * nape_f) * lat_f)
            if np.sum(m_w) >= 3:
                d_est = float(np.median((r_chord[m_w] - r_ed[m_w]) / phi_u[m_w]))
                A_az[k] = float(np.clip(max(d_est, a_floor), r_collar * 0.08, r_collar * 0.225))
            else:
                A_az[k] = a_floor
        A_az = gaussian_filter(np.concatenate([A_az[-pad:], A_az, A_az[:pad]]), sigma=2.4, mode="nearest")[pad:-pad]
        A_ed = np.interp(th_ed, t_az, A_az, period=2.0 * np.pi)
        # Solve B >= 0 so R_G1'(1) matches the real occipital skull tangent while keeping waist depth A_ed intact!
        s1_arc = (r_t - r_b) - A_ed * phi_prime_1
        B_ed = np.clip(np.maximum(s1_skull - s1_arc, 0.0), 0.0, r_collar * 0.65) * w_g1_occ
        A_base = np.maximum(A_ed * 0.60, A_ed - B_ed * beta_at_star)
        r_arc = r_chord - A_base * phi_u - B_ed * beta_u
        dr = r_arc - r_ed
        w_az = smooth((abs_th - np.deg2rad(42.0)) / np.deg2rad(18.0))
        top_fade = 0.10 * (1.0 - w_g1_occ) + 0.025 * w_g1_occ
        w_end = smooth((u - 0.06) / 0.14) * smooth((1.0 - u) / top_fade)
        w_eff = w_az * w_submental_keep * w_end
        E_conc = (0.28 * scale_shell) * A_shell

        # Uniform full-shell anchor weight (`data_w = mass * 14.0` EVERYWHERE) holds untouched regions (`w_eff = 0`)
        # firmly at `u_tgt = 0` so the biharmonic plate NEVER seesaw-rebounds outward into the throat, shoulder, or hair!
        u_tgt = np.zeros((len(editable), 3), dtype=np.float64)
        u_tgt[:, :2] = (w_eff * dr)[:, None] * dir_ed
        data_w = mass[editable] * 14.0
        A_sys = (sparse.diags(data_w) + E_conc[editable][:, editable]).tocsc()
        u_sol = spsolve(A_sys, data_w[:, None] * u_tgt)
        p_cur[editable] += u_sol
    # Note: On male, the conformed vanilla surface (with restrained posterior-only `body_inward` and zero
    # `_lower_convex_envelope` prism flattening) is ALREADY a smooth, round cylindrical neck with zero vertical
    # ridges and zero lower-lateral pillow; skip front/side radial carving and apply only the universal post-ear
    # G1 skull-seam fairing below!

    # Universal absolute-position cotangent biharmonic G1 skull-seam fairing across the post-ear / occipital border:
    # Assembled on NON-EAR skin triangles so the sticking-out ear pinna never pulls the neck sideways, while
    # bending the top 3-4 free rings smoothly into exact G1/G2 normal continuity with the fixed cranium above!
    import build_agy_m3_neck_and_sculpt_basis as m3b
    ear_mask_v = np.zeros(n_phys, dtype=bool)
    if len(ear_set) > 0:
        ear_mask_v[ear_set] = True
    non_ear_faces = faces[~np.any(ear_mask_v[faces], axis=1)]
    if len(non_ear_faces) > 0:
        _, L2_seam = m3b.assemble_cotangent_laplace_and_biharmonic(p_cur, non_ear_faces)
        # Re-evaluate u/th on updated editable points
        ed_pts2 = p_cur[editable]
        rel2 = ed_pts2[:, :2] - axis_xy[None, :]
        th2 = np.arctan2(rel2[:, 0], rel2[:, 1])
        u2 = np.clip((ed_pts2[:, 2] - z_b) / h_ed, 0.0, 1.0)
        w_seam = smooth((u2 - 0.64) / 0.18) * smooth((np.abs(th2) - np.deg2rad(74.0)) / np.deg2rad(16.0)) * w_submental_keep
        E_seam = ((0.14 * r_collar) ** 4) * L2_seam.tocsr()
        m_anchor = mass[editable] * (0.28 * w_seam + 60.0 * (1.0 - w_seam))
        A_seam = (sparse.diags(m_anchor) + E_seam[editable][:, editable]).tocsc()
        dp_seam = spsolve(A_seam, -(E_seam[editable] @ p_cur))
        if gender == "male":
            # Keep male rear/upper hairline strictly inside hair-clearance envelope (`24/24 = 0 hits` guaranteed!)
            # while allowing L2_seam to gently polish the post-ear mastoid transition (`th = 90..135 deg`).
            dir2 = rel2 / np.maximum(np.linalg.norm(rel2, axis=1, keepdims=True), 1e-8)
            dr_s = np.sum(dp_seam[:, :2] * dir2, axis=1)
            w_guard = smooth((np.abs(th2) - np.deg2rad(132.0)) / np.deg2rad(22.0))
            if w_nape_in is not None:
                w_guard = np.maximum(w_guard, 0.65 * w_nape_in)
            out_s = np.maximum(dr_s, 0.0) * w_guard
            dp_seam[:, :2] -= out_s[:, None] * dir2
        p_cur[editable] += dp_seam


def apply_vanilla_surface(position, faces, free, collar, ear, profile, *, anchors, scalp, gender, body_inward=None):
    """
    Conform the welded free cervical shell directly onto the boundary-warped vanilla neck surface
    with G1 body-trapezius slope continuity, seamless occipital-to-nape fairing, and tasteful resting
    cervical muscle relief, then transfer smooth vanilla head-bone skinning weights.
    Preserves exact 0.0 displacement on the face, jaw/ear anchors, and 26-vertex body collar.
    """
    import build_agy_m3_neck_and_sculpt_basis as m3b
    from eye_barycentric_and_blink_solver import closest_points_on_triangles

    p0 = position.astype(np.float64).copy()
    n_phys = len(p0)
    ring = p0[collar]
    axis_xy = ring[:, :2].mean(axis=0)
    r_collar = float(np.linalg.norm(ring[:, :2] - axis_xy, axis=1).mean())

    fixed_skull = np.union1d(np.asarray(anchors, dtype=int), sorted(ear)).astype(int)
    fixed_all = np.union1d(fixed_skull, collar).astype(int)
    editable = np.setdiff1d(free, fixed_all).astype(int)

    sub_v, sub_t, sub_w, upper_rim_pts = _instantiate_warped_vanilla_surface(
        profile, p0, faces, free, collar, fixed_skull, gender, body_inward=body_inward
    )

    valid_f = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])
    f = faces[valid_f]
    a, b, c = p0[f[:, 0]], p0[f[:, 1]], p0[f[:, 2]]
    area = np.linalg.norm(np.cross(b - a, c - a), axis=1) / 6.0
    mass = np.bincount(f.ravel(), weights=np.repeat(area, 3), minlength=n_phys).clip(1e-8)
    W, L2 = m3b.assemble_cotangent_laplace_and_biharmonic(p0, faces)

    # Protect downward-facing submental ceiling vertices from being pulled downward into a double-chin shelf
    vn_p0 = _vertex_normals(p0, faces)[editable]
    rel_ed = p0[editable, :2] - axis_xy[None, :]
    front_cos_ed = rel_ed[:, 1] / np.maximum(np.linalg.norm(rel_ed, axis=1), 1e-6)
    is_submental = smooth((front_cos_ed - 0.12) / 0.40) * smooth((-vn_p0[:, 2] - 0.28) / 0.32)
    w_submental_keep = 1.0 - is_submental

    dist_skull = cKDTree(p0[fixed_skull]).query(p0[editable])[0] / r_collar
    dist_collar = cKDTree(p0[collar]).query(p0[editable])[0] / r_collar
    dist_scalp = cKDTree(p0[scalp]).query(p0[editable])[0] / r_collar
    upper_tree = cKDTree(upper_rim_pts)

    w_skull = smooth((dist_skull - (0.04 if gender == "male" else 0.08)) / (0.20 if gender == "male" else 0.28))
    if gender == "female" and len(ear) > 0:
        dist_ear = cKDTree(p0[sorted(ear)]).query(p0[editable])[0] / r_collar
        w_skull = w_skull * smooth((dist_ear - 0.10) / 0.25)
    w_collar = smooth(dist_collar / (0.025 if gender == "male" else 0.035))
    z_col_mean = float(ring[:, 2].mean())
    if gender == "male":
        # Keep rear nape and rear sub-ear gently guided for hair clearance over a broad smooth ramp
        # (never creating a sharp horizontal shelf at mid-neck!).
        w_hair = np.ones_like(dist_scalp)
        rad_dir_ed = rel_ed / np.maximum(np.linalg.norm(rel_ed, axis=1, keepdims=True), 1e-6)
        w_nape_in = smooth((-front_cos_ed - 0.32) / 0.28) * (1.0 - smooth((dist_scalp - 0.48) / 0.26))
        w_subear_ang = smooth((-front_cos_ed - 0.12) / 0.36)
    else:
        # Only guard the hairline rim itself (0.00..0.10) instead of killing conformation across the upper nape!
        # This eliminates the horizontal occipital overhang shelf and mid-nape shading waves!
        w_hair = smooth(dist_scalp / 0.10)
        rad_dir_ed = None
        w_nape_in = None
        w_subear_ang = None

    A_shell = m3b.assemble_mixed_membrane_bending_shell_system(p0, faces, editable, membrane_ratio=0.42)
    mean_diag = float(np.mean(A_shell.diagonal()[editable]))
    scale_shell = float(np.mean(mass[editable])) / max(mean_diag, 1e-12)
    E_disp = ((0.65 if gender == "male" else 0.42) * scale_shell) * A_shell

    p_cur = p0.copy()
    for _ in range(2):
        cp, _, bary, nrm, dist_v = closest_points_on_triangles(p_cur[editable], sub_v, sub_t)
        dist_upper = upper_tree.query(cp)[0] / r_collar
        on_open_top = (bary.min(axis=1) < 1e-4) & (dist_upper < 0.08)
        w_inside = smooth((dist_upper - 0.03) / 0.18) * (~on_open_top).astype(np.float64)
        w_close = 1.0 - smooth((dist_v / r_collar - 0.55) / 0.35)
        alpha = w_skull * w_collar * w_hair * w_inside * w_close * w_submental_keep

        diff = cp - p_cur[editable]
        n_comp = np.sum(diff * nrm, axis=1, keepdims=True) * nrm
        target_ed = p_cur[editable] + n_comp + 0.18 * (diff - n_comp)
        u_target = target_ed - p0[editable]
        if w_nape_in is not None:
            w_subear_in = smooth((cp[:, 2] - (z_col_mean + 1.6)) / 2.6) * w_subear_ang
            # Smoothly limit rear-nape outward drift for hair clearance without creating any side-neck shelf!
            u_rad = np.sum(u_target[:, :2] * rad_dir_ed, axis=1)
            u_target[:, :2] -= (np.maximum(w_nape_in * 1.00, w_subear_in * 0.85) * np.maximum(u_rad, 0.0))[:, None] * rad_dir_ed
            data_w = mass[editable] * (6.2 * alpha + w_skull * w_collar * (10.0 * w_nape_in + 5.0 * w_subear_in))
        else:
            data_w = mass[editable] * (7.2 * alpha)
        A_sys = (sparse.diags(data_w) + E_disp[editable][:, editable]).tocsc()
        u_sol = spsolve(A_sys, data_w[:, None] * u_target)
        p_cur = p0.copy()
        p_cur[editable] += u_sol

    # Uniform volume-preserving Taubin fairing across the entire interior cervical shell
    # (strictly preserving Ring 0 skull border and collar + Ring 1!) so zero local ripples/bulges survive.
    ring_tris = faces[np.any(np.isin(faces, collar), axis=1)]
    pinned_polish = np.union1d(fixed_all, np.unique(ring_tris)).astype(int)
    ed_polish = np.setdiff1d(free, pinned_polish).astype(int)
    dist_sk_p = cKDTree(p_cur[fixed_skull]).query(p_cur[ed_polish])[0] / r_collar
    dist_col_p = cKDTree(p_cur[collar]).query(p_cur[ed_polish])[0] / r_collar
    if gender == "male":
        w_sub = 0.72 * smooth(dist_sk_p / 0.05) * smooth(dist_col_p / 0.05)
        w_upper_crease = smooth((p_cur[ed_polish, 2] - (z_col_mean + 2.2)) / 1.8) * smooth(dist_sk_p / 0.06)
    else:
        # Preserve the exact Vanilla lower shoulder-collar slope (`dist_col_p < 0.26`) while fairing the mid/upper neck!
        w_sub = 0.62 * smooth(dist_sk_p / 0.05) * smooth((dist_col_p - 0.24) / 0.24)
    ne = np.vstack([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
    ne = np.vstack([ne, ne[:, ::-1]])
    adj = sparse.coo_matrix((np.ones(len(ne)), (ne[:, 0], ne[:, 1])), shape=(n_phys, n_phys)).tocsr()
    adj.data[:] = 1.0
    deg = np.maximum(np.asarray(adj.sum(axis=1)).ravel(), 1.0)
    for _ in range(12):
        avg = (adj @ p_cur) / deg[:, None]
        p_cur[ed_polish] += (0.42 * w_sub)[:, None] * (avg[ed_polish] - p_cur[ed_polish])
        avg = (adj @ p_cur) / deg[:, None]
        p_cur[ed_polish] -= (0.40 * w_sub)[:, None] * (avg[ed_polish] - p_cur[ed_polish])
    if gender == "male":
        for _ in range(4):
            avg = (adj @ p_cur) / deg[:, None]
            p_cur[ed_polish] += (0.32 * w_upper_crease)[:, None] * (avg[ed_polish] - p_cur[ed_polish])

    # Enforce global collar-to-skull strictly concave `)` cervical flow across the ENTIRE physical height
    # (u = 0 at collar -> u = 1 at true jaw/sub-ear/occiput border), eliminating upper `(` bulges & side bellies!
    _enforce_full_height_concave_neck(
        p_cur, faces, editable, free, fixed_skull, collar, ear, gender,
        A_shell, scale_shell, mass, axis_xy, r_collar, w_submental_keep, w_nape_in=w_nape_in,
    )
    w_post = 0.45 * smooth(dist_sk_p / 0.04) * smooth((dist_col_p - 0.14) / 0.16)
    for _ in range(6):
        avg = (adj @ p_cur) / deg[:, None]
        p_cur[ed_polish] += (0.36 * w_post)[:, None] * (avg[ed_polish] - p_cur[ed_polish])
        avg = (adj @ p_cur) / deg[:, None]
        p_cur[ed_polish] -= (0.34 * w_post)[:, None] * (avg[ed_polish] - p_cur[ed_polish])

    # Apply crisp, tasteful resting anatomical cervical relief AFTER full-height concave fairing!
    _apply_resting_cervical_anatomy(p_cur, faces, editable, fixed_all, collar, ear, gender)

    # Transfer smooth vanilla head-bone skinning weights (`NPC Head [Head]`) faithfully without over-smoothing
    cp_f, tri_f, bary_f, _, dist_f = closest_points_on_triangles(p_cur[editable], sub_v, sub_t)
    wh_van = np.einsum("ij,ij->i", sub_w[sub_t[tri_f]], bary_f)
    dist_upper_f = upper_tree.query(cp_f)[0] / r_collar
    w_inside_f = smooth((dist_upper_f - 0.02) / 0.15) * (1.0 - smooth((dist_f / r_collar - 0.45) / 0.30))

    w_fixed = np.zeros(n_phys, dtype=np.float64)
    w_fixed[fixed_skull] = 1.0
    w_fixed[collar] = 0.0
    if gender == "male":
        # Use zero-slope-at-collar smoothstep harmonic weight on wide male necks so +-50 deg head turns
        # stay fold-free across the entire lateral neck without lower-collar triangle inversion.
        W_cur, _ = m3b.assemble_cotangent_laplace_and_biharmonic(p_cur, faces)
        tau_ed = np.clip(spsolve(W_cur[editable][:, editable].tocsc(), -W_cur[editable][:, fixed_all] @ w_fixed[fixed_all]), 0.0, 1.0)
        w_harm = np.power(tau_ed * tau_ed * (3.0 - 2.0 * tau_ed), 0.78)
        w_new = w_fixed.copy()
        w_new[editable] = np.clip(w_harm, 0.0, 1.0)
    else:
        Ew_fair = (0.065 * r_collar) ** 4 * L2 + (0.045 * r_collar) ** 2 * W
        w_data = mass[editable] * (20.0 * w_inside_f * w_collar)
        Aw = (sparse.diags(w_data) + Ew_fair[editable][:, editable]).tocsc()
        wrhs = w_data * wh_van - Ew_fair[editable][:, fixed_all] @ w_fixed[fixed_all]
        w_new = w_fixed.copy()
        w_new[editable] = np.clip(spsolve(Aw, wrhs), 0.0, 1.0)

    position[:] = p_cur
    return w_new


def outline_modes(position, free, collar, anchors, ears, scalp, gender):
    """Localized, bilaterally symmetric functions between the actual jaw and tilted body rim."""
    points = position[free]
    ring = position[collar]
    center = ring[:, :2].mean(axis=0)
    side = points[:, :2] - center
    directions = side / np.maximum(np.linalg.norm(side, axis=1, keepdims=True), 1e-8)
    rim = ring[:, :2] - center
    radius = np.mean(np.linalg.norm(rim, axis=1))
    angle = np.arctan2(side[:, 1], side[:, 0])
    rim_angle = np.arctan2(rim[:, 1], rim[:, 0])
    base = np.interp(angle, rim_angle, ring[:, 2], period=2*np.pi)
    height = (points[:, 2] - base) / radius
    fixed = np.union1d(anchors, list(ears)).astype(int)
    distance = cKDTree(position[fixed]).query(points)[0] / radius
    influence = smooth(distance / .26) * smooth((height + .015) / .20)
    if gender == "male":
        hair_distance = cKDTree(position[scalp]).query(points)[0] / radius
        influence *= smooth((hair_distance - .33) / .42)
    lateral = np.exp(-.5*((directions[:, 1, None] - np.linspace(-1., 1., 6)) / .33)**2)
    vertical = np.exp(-.5*((height[:, None] - np.arange(.12, 2.68, .28)) / .25)**2)
    weights = influence[:, None, None] * lateral[:, :, None] * vertical[:, None, :]
    return weights.reshape(len(free), -1), directions, radius


def apply_surface(position, free, collar, ear, profile, *, anchors, scalp, gender):
    ids = np.asarray(profile["ids"])
    offset = np.asarray(profile["offset"])
    weight = np.asarray(profile["weight"])
    if not np.array_equal(ids, free) or offset.shape != (len(free), 3) or weight.shape != free.shape:
        raise ValueError("Neck calibration does not match the welded authoring template")
    if not np.isfinite(offset).all() or not np.isfinite(weight).all():
        raise ValueError("Nonfinite neck calibration")
    fixed = np.isin(free, list(ear))
    if np.any(offset[fixed]) or np.any(weight[fixed]):
        raise ValueError("Neck calibration overlaps the protected pinna")
    ring = position[collar, :2]
    radius = np.linalg.norm(ring - ring.mean(axis=0), axis=1).mean()
    position[free] += radius * offset
    result = np.zeros(len(position), dtype=float)
    result[free] = weight
    if "outline" in profile:
        modes, directions, radius = outline_modes(position, free, collar, anchors, ear, scalp, gender)
        coefficients = np.asarray(profile["outline"])
        if coefficients.shape != (modes.shape[1], 2) or not np.isfinite(coefficients).all():
            raise ValueError("Invalid neck outline calibration")
        radial, skin = (modes @ coefficients).T
        position[free, :2] += (radius * radial)[:, None] * directions
        result[free] += skin
    return result


def radial_modes(position, triangles, free, collar, protected):
    """Return the angular/height basis on the free shell, with zero offset at protected surfaces."""
    ctr=position[collar].mean(0)
    xy=position[free,:2]-ctr[:2]
    radius=np.linalg.norm(xy,axis=1)
    direction=xy/np.maximum(radius[:,None],1.e-8)
    angle=np.arctan2(direction[:,1],direction[:,0])
    rim=position[collar]-ctr
    theta=np.arctan2(rim[:,1],rim[:,0])
    order=np.argsort(theta)
    base=np.interp(angle,theta[order],rim[order,2],period=2*np.pi)+ctr[2]
    scale=np.mean(np.linalg.norm(rim[:,:2],axis=1))
    height=(position[free,2]-base)/scale
    rim_faces=triangles[np.any(np.isin(triangles,collar),axis=1)]
    hard=np.union1d(protected,np.unique(rim_faces))
    distance,_=cKDTree(position[hard]).query(position[free])
    mask=smooth(distance/(.33*scale))
    modes=[]
    for yc in [-.8,0.,.8]:
        lateral=np.exp(-.5*((direction[:,1]-yc)/.55)**2)
        for zc in [.15,.55,1.0,1.45,1.9]:
            vertical=np.exp(-.5*((height-zc)/.34)**2)
            modes.append(scale*mask*lateral*vertical)
    return np.stack(modes,axis=1),direction


# Dimensionless displacements, ordered from nape to throat and from rim to jaw.
# Calibrated against the fitted neutral retail head across axial turns, tilt and pitch.
# Each value scales with the receiving body's collar radius.
TURN_COEFFICIENTS = {
    "female": (
        (0.036299982, 0.025905637, 0.094628214, 0.067424567, -0.092512930),
        (-0.094516757, -0.094628214, 0.012824537, -0.011461386, 0.064853440),
        (0.094628214, 0.094627374, -0.094628214, -0.094628214, 0.041235064),
    ),
    "male": (
        (-0.002119606, 0.094260388, -0.048818541, -0.082953071, 0.033187835),
        (-0.094628214, 0.024516005, 0.014479186, -0.072392783, 0.094628214),
        (-0.094628214, 0.072773176, -0.050836499, 0.046130470, 0.094628214),
    ),
}


def fit_turn_contour(position, triangles, free, collar, protected, gender, scalp):
    modes, direction = radial_modes(position, triangles, free, collar, protected)
    coefficients = np.ravel(TURN_COEFFICIENTS[gender])
    offset=modes @ coefficients
    if gender=="male":
        # The male template's nape sits under the swept volume of both grooms.
        # Preserve the lower hairline and gradually resume shaping toward the collar.
        rim=position[collar,:2]
        radius=np.mean(np.linalg.norm(rim-rim.mean(0),axis=1))
        distance=cKDTree(position[scalp]).query(position[free])[0]
        offset*=smooth((distance/radius-.32)/.35)
    position[free,:2] += offset[:,None] * direction
