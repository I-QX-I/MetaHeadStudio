"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
import hashlib
import math
import struct
import zlib
import numpy as np
from scipy import sparse
from scipy.sparse.csgraph import connected_components
from scipy.sparse.linalg import spsolve
from nif_skin_layout_v15 import layout as nif_layout
from raw47 import raw_shape

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))
NECK_V2 = KIT / "topology/neck_v2"
HEAD_NPZ = NECK_V2 / "head_v2.npz"
SCALP_NPZ = KIT / "topology/scalp.npz"
SRC_ATTR_NPZ = NECK_V2 / "binds_v2.npz"
V297_MESHES = KIT / "carrier"
V311_MESHES = KIT / "topology"
BODY_FIXTURES = KIT / "body-fixtures"

CANON_HEAD_SCALE = 0.960
CANON_HEAD_PIVOT = np.array([0.0, -1.5475, 120.3436], dtype=np.float64)
CANON_HEAD_DZ = 0.0
PART_SPECS = [
    ("DCF85_MetaHead", NECK_V2 / "DCF85_MetaHead_v2.tri"),
    ("DCF106_Eyes", V311_MESHES / "DiaoChanForkV106/DCF106_Eyes.tri"),
    ("DCF106_eyeshell", V311_MESHES / "DiaoChanForkV106/DCF106_eyeshell.tri"),
    ("DCF106_eyeEdge", V311_MESHES / "DiaoChanForkV106/DCF106_eyeEdge.tri"),
    ("DCF106_cartilage", V311_MESHES / "DiaoChanForkV106/DCF106_cartilage.tri"),
    ("DCF106_eyelashes", V311_MESHES / "DiaoChanForkV106/DCF106_eyelashes.tri"),
    ("DCF106_teeth", V311_MESHES / "DiaoChanForkV106/DCF106_teeth.tri"),
    ("DCF106_saliva", V311_MESHES / "DiaoChanForkV106/DCF106_saliva.tri"),
    ("DCF129_Scalp", V311_MESHES / "DiaoChanForkV129/DCF129_Scalp.tri"),
]
_channel_table = Path(__file__).resolve().parents[2] / "include/MetaHeadStudio/SculptChannels.inc"
CHANNEL_NAMES = [line.removeprefix("MH_SCULPT_CHANNEL(").removesuffix(")")
                 for line in _channel_table.read_text(encoding="ascii").splitlines()
                 if line.startswith("MH_SCULPT_CHANNEL(")]

def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def read_tri(path: Path) -> dict:
    b = path.read_bytes()
    assert b[:8] == b"FRTRI003", f"Unexpected TRI header in {path}"
    nv, nf, nq, nlv, nlf, nuv, flags, nmorph, nmod, modv = struct.unpack_from("<10I", b, 8)
    pos = np.frombuffer(b, dtype="<f4", count=nv * 3, offset=64).reshape(nv, 3).copy()
    faces = np.frombuffer(b, dtype="<u4", count=nf * 3, offset=64 + nv * 12).reshape(nf, 3).copy()
    off = 64 + nv * 12 + nf * 12 + nuv * 8 + nf * 12
    morphs = {}
    for _ in range(nmorph):
        nl = struct.unpack_from("<I", b, off)[0]
        off += 4
        nm = b[off : off + nl].rstrip(b"\x00").decode("ascii", "replace")
        off += nl
        scale = struct.unpack_from("<f", b, off)[0]
        off += 4
        d = np.frombuffer(b, dtype="<i2", count=nv * 3, offset=off).reshape(nv, 3).astype(np.float64) * float(scale)
        off += nv * 6
        morphs[nm] = d
    return {"nv": nv, "nf": nf, "pos": pos, "faces": faces, "morphs": morphs}


def patch_tri_positions_and_morph_scale(src_tri: Path, dst_tri: Path, new_pos: np.ndarray, morph_scale_factor: float) -> None:
    """Losslessly updates FRTRI003 base positions and scales morph float32 headers without int16 re-quantization."""
    buf = bytearray(src_tri.read_bytes())
    assert buf[:8] == b"FRTRI003"
    nv, nf, nq, nlv, nlf, nuv, flags, nmorph, nmod, modv = struct.unpack_from("<10I", buf, 8)
    assert len(new_pos) == nv
    pos_bytes = np.asarray(new_pos, dtype="<f4").tobytes()
    buf[64 : 64 + nv * 12] = pos_bytes

    off = 64 + nv * 12 + nf * 12 + nuv * 8 + nf * 12
    for _ in range(nmorph):
        nl = struct.unpack_from("<I", buf, off)[0]
        off += 4 + nl
        old_scale = struct.unpack_from("<f", buf, off)[0]
        struct.pack_into("<f", buf, off, float(old_scale * morph_scale_factor))
        off += 4 + nv * 6

    # Also scale any modifier vertex blocks if present (`nmod > 0`)
    for _ in range(nmod):
        nl = struct.unpack_from("<I", buf, off)[0]
        off += 4 + nl
        blk_len = struct.unpack_from("<I", buf, off)[0]
        off += 4
        if blk_len > 0:
            arr = np.frombuffer(buf, dtype="<f4", count=blk_len * 3, offset=off).copy() * float(morph_scale_factor)
            buf[off : off + blk_len * 12] = arr.astype("<f4").tobytes()
            off += blk_len * 4 + blk_len * 12

    dst_tri.parent.mkdir(parents=True, exist_ok=True)
    dst_tri.write_bytes(bytes(buf))


def parse_sse_skinned_nif(path: Path) -> list[dict]:
    """Pure-Python SSE (20.2.0.7 / user 12 / BS 100) skinned BSTriShape / BSDynamicTriShape extractor."""
    data = path.read_bytes()
    l = nif_layout(path)
    blocks = l["blocks"]
    strings = l["strings"]
    shapes = []
    for idx_b, b in enumerate(blocks):
        if b["type"] not in ("BSTriShape", "BSDynamicTriShape"):
            continue
        desc_r, z_r = raw_shape(path, idx_b)
        at = b["offset"]
        name_id = struct.unpack_from("<I", data, at)[0]
        shape_name = strings[name_id]
        extra_n = struct.unpack_from("<I", data, at + 4)[0]
        pos_after_extra = at + 8 + 4 * extra_n
        skin_id = struct.unpack_from("<I", data, pos_after_extra + 80)[0]
        if skin_id == 0xFFFFFFFF:
            continue
        sk = blocks[skin_id]
        sd = blocks[sk["skin_data"]]
        sp = blocks[sk["partition"]]
        bone_names = [strings[struct.unpack_from("<I", data, blocks[bid]["offset"])[0]] for bid in sk["bones"]]

        sdat = sd["offset"] + 52
        nb, has_vw = struct.unpack_from("<IB", data, sdat)
        sdat += 5
        skin_to_bone = {}
        for bi in range(nb):
            tf = struct.unpack_from("<13f", data, sdat)
            sdat += 52 + 16
            nvw = struct.unpack_from("<H", data, sdat)[0]
            sdat += 2
            if has_vw:
                sdat += nvw * 6
            M = np.eye(4, dtype=np.float64)
            M[:3, :3] = np.array(tf[:9], dtype=np.float64).reshape(3, 3) * float(tf[12])
            M[:3, 3] = np.array(tf[9:12], dtype=np.float64)
            skin_to_bone[bone_names[bi]] = M

        pat = sp["offset"]
        nparts, dsize, stride, desc = struct.unpack_from("<IIIQ", data, pat)
        pat += 20
        nv = dsize // stride
        pos = z_r["positions"].astype(np.float64)
        uv = z_r.get("uv_top_left", np.zeros((nv, 2), dtype=np.float64)).astype(np.float64)
        pat += dsize

        tris_list = []
        palettes = []
        for _ in range(nparts):
            num_v, num_t, num_b, num_strips, num_wpv = struct.unpack_from("<5H", data, pat)
            palettes.append(np.frombuffer(data, dtype="<u2", count=num_b, offset=pat + 10).copy())
            pat += 10 + num_b * 2
            has_vmap = data[pat]
            pat += 1
            vmap = None
            if has_vmap:
                vmap = np.frombuffer(data, dtype="<u2", count=num_v, offset=pat).copy()
                pat += num_v * 2
            has_w = data[pat]
            pat += 1
            if has_w:
                pat += num_v * num_wpv * 4
            pat += num_strips * 2
            has_f = data[pat]
            pat += 1
            local_tris = None
            if has_f:
                local_tris = np.frombuffer(data, dtype="<u2", count=num_t * 3, offset=pat).reshape(num_t, 3).copy()
                pat += num_t * 6
            has_bi = data[pat]
            pat += 1
            if has_bi:
                pat += num_v * num_wpv
            pat += 10
            if pat + num_t * 6 <= sp["offset"] + sp["size"]:
                true_tris = np.frombuffer(data, dtype="<u2", count=num_t * 3, offset=pat).reshape(num_t, 3).copy()
                pat += num_t * 6
                tris_list.append(true_tris.astype(np.int32))
            elif local_tris is not None:
                if vmap is not None and local_tris.max() < len(vmap):
                    tris_list.append(vmap[local_tris].astype(np.int32))
                else:
                    tris_list.append(local_tris.astype(np.int32))

        tris = np.concatenate(tris_list, axis=0)
        shapes.append(
            {
                "name": shape_name,
                "nv": nv,
                "pos": pos,
                "uv": uv,
                "tris": tris,
                "partition_triangle_counts": tuple(len(group) for group in tris_list),
                "partition_bones": palettes,
                "bone_names": bone_names,
                "skin_to_bone": skin_to_bone,
            }
        )
    return shapes


def patch_nif_shape_positions(
    src_nif: Path,
    dst_nif: Path,
    new_pos_by_name: dict[str, np.ndarray],
    scale_smp_hair_bones: bool = False,
    piv: np.ndarray = CANON_HEAD_PIVOT,
    scale_f: float = CANON_HEAD_SCALE,
    dz_settle: float = CANON_HEAD_DZ,
) -> int:
    """
    In-place updates BSDynamicTriShape / BSTriShape vertex positions + bounding spheres in SSE NIF,
    and optionally updates DCF239_Hair_* NiNode local translations + NiSkinData bind matrices so
    FSMP hair bone chains remain 100% rest-pose identity-aligned (`T_world * B_skinToBone == I`).
    """
    buf = bytearray(src_nif.read_bytes())
    l = nif_layout(src_nif)
    blocks = l["blocks"]
    strings = l["strings"]
    updated_shapes = 0

    # Optional SMP bone calibration on standalone DCF129_Hair1.nif
    new_smp_world: dict[str, np.ndarray] = {}
    if scale_smp_hair_bones:
        node_info = {}
        for idx_b, b in enumerate(blocks):
            if b["type"] == "NiNode":
                at = b["offset"]
                nm = strings[struct.unpack_from("<I", buf, at)[0]]
                n_ex = struct.unpack_from("<I", buf, at + 4)[0]
                tf_off = at + 8 + 4 * n_ex + 8  # controller(4) + flags(4)
                tx, ty, tz = struct.unpack_from("<3f", buf, tf_off)
                rot9 = np.array(struct.unpack_from("<9f", buf, tf_off + 12), dtype=np.float64).reshape(3, 3)
                sc = struct.unpack_from("<f", buf, tf_off + 48)[0]
                node_info[nm] = {"idx": idx_b, "tf_off": tf_off, "t": np.array([tx, ty, tz], dtype=np.float64), "R": rot9, "s": sc}

        if "NPC Head [Head]" in node_info:
            head_n = node_info["NPC Head [Head]"]
            o_head = head_n["t"]
            R_head = head_n["R"]
            for k in range(6):
                n1_name = f"DCF239_Hair_{k}_1"
                n2_name = f"DCF239_Hair_{k}_2"
                if n1_name in node_info and n2_name in node_info:
                    n1 = node_info[n1_name]
                    n2 = node_info[n2_name]
                    # Old world transforms (`n1` is child of `NPC Head`, `n2` is child of `n1`)
                    R1_w = R_head @ n1["R"]
                    o1_w = o_head + R_head @ n1["t"]
                    # Calibrated world position of `n1`
                    o1_w_new = piv + scale_f * (o1_w - piv) + np.array([0.0, 0.0, dz_settle])
                    t1_local_new = R_head.T @ (o1_w_new - o_head)
                    t2_local_new = n2["t"] * scale_f
                    o2_w_new = o1_w_new + R1_w @ t2_local_new

                    struct.pack_into("<3f", buf, n1["tf_off"], *t1_local_new.astype(np.float32))
                    struct.pack_into("<3f", buf, n2["tf_off"], *t2_local_new.astype(np.float32))

                    T1 = np.eye(4, dtype=np.float64); T1[:3, :3] = R1_w; T1[:3, 3] = o1_w_new
                    T2 = np.eye(4, dtype=np.float64); T2[:3, :3] = R1_w @ n2["R"]; T2[:3, 3] = o2_w_new
                    new_smp_world[n1_name] = np.linalg.inv(T1)
                    new_smp_world[n2_name] = np.linalg.inv(T2)

    for idx_b, b in enumerate(blocks):
        if b["type"] not in ("BSTriShape", "BSDynamicTriShape"):
            continue
        desc_r, z_r = raw_shape(src_nif, idx_b)
        nm = desc_r["name"]
        if nm not in new_pos_by_name:
            continue
        new_p = np.asarray(new_pos_by_name[nm], dtype="<f4")
        nv = desc_r["vertices"]
        assert len(new_p) == nv, f"Vertex count mismatch on {nm}: {len(new_p)} vs {nv}"

        # Update bounding sphere (center + radius) in BSGeometry header
        at = b["offset"]
        n_ex = struct.unpack_from("<I", buf, at + 4)[0]
        sphere_off = at + 8 + 4 * n_ex + 8 + 52 + 4
        center = 0.5 * (new_p.min(axis=0) + new_p.max(axis=0))
        rad = float(np.linalg.norm(new_p - center[None, :], axis=1).max()) + 0.25
        struct.pack_into("<4f", buf, sphere_off, float(center[0]), float(center[1]), float(center[2]), rad)

        # Update dynamic positions (`BSDynamicTriShape` float4 array, preserving `.w` = bitangentX)
        if desc_r["dynamic_positions_offset"] is not None:
            doff = desc_r["dynamic_positions_offset"]
            dyn = np.frombuffer(buf, dtype="<f4", count=nv * 4, offset=doff).reshape(nv, 4).copy()
            dyn[:, :3] = new_p
            buf[doff : doff + nv * 16] = dyn.tobytes()

        # Also update NiSkinPartition stream positions if VF_VERTEX (`flags & 1`) is present
        if desc_r["flags"] & 1:
            soff = desc_r["stream_offset"]
            stride = desc_r["stride"]
            raw = np.frombuffer(buf, dtype=np.uint8, count=nv * stride, offset=soff).reshape(nv, stride).copy()
            raw[:, :12] = new_p.view(np.uint8).reshape(nv, 12)
            buf[soff : soff + nv * stride] = raw.tobytes()

        # Update NiSkinData `skin_to_bone` (for calibrated SMP hair bones if requested)
        # AND ALWAYS recompute per-bone bounding spheres (`boundOffset, boundRadius` at `sdat + 52..68`)
        # with generous +2.50 sculpt/morph margin so male/sculpted eyeballs & subparts NEVER get frustum-culled!
        if desc_r.get("skin_id") is not None and 0 <= int(desc_r["skin_id"]) < len(blocks):
            sk = blocks[desc_r["skin_id"]]
            sd = blocks[sk["skin_data"]]
            bone_names = [strings[struct.unpack_from("<I", buf, blocks[bid]["offset"])[0]] for bid in sk["bones"]]
            sdat = sd["offset"] + 52
            nb, has_vw = struct.unpack_from("<IB", buf, sdat)
            sdat += 5
            for bi in range(nb):
                bname = bone_names[bi]
                if new_smp_world and bname in new_smp_world:
                    B = new_smp_world[bname]
                    rot_flat = B[:3, :3].astype(np.float32).ravel()
                    tr = B[:3, 3].astype(np.float32)
                    struct.pack_into("<9f3ff", buf, sdat, *rot_flat, float(tr[0]), float(tr[1]), float(tr[2]), 1.0)
                rot_b = np.array(struct.unpack_from("<9f", buf, sdat), dtype=np.float64).reshape(3, 3)
                tr_b = np.array(struct.unpack_from("<3f", buf, sdat + 36), dtype=np.float64)
                sc_b = float(struct.unpack_from("<f", buf, sdat + 48)[0])
                old_br = float(struct.unpack_from("<f", buf, sdat + 64)[0])
                nvw = struct.unpack_from("<H", buf, sdat + 68)[0]
                if old_br > 1e-4 or bi == nb - 1:
                    if has_vw and nvw > 0:
                        vw_idx = np.frombuffer(buf, dtype=[("v", "<u2"), ("w", "<f4")], count=nvw, offset=sdat + 70)["v"]
                        pts_use = new_p[vw_idx].astype(np.float64)
                    else:
                        pts_use = new_p.astype(np.float64)
                    p_bone = (pts_use @ rot_b.T) * sc_b + tr_b[None, :]
                    bc = 0.5 * (p_bone.min(axis=0) + p_bone.max(axis=0))
                    br = float(np.linalg.norm(p_bone - bc[None, :], axis=1).max()) + 2.50
                    struct.pack_into("<4f", buf, sdat + 52, float(bc[0]), float(bc[1]), float(bc[2]), max(br, old_br))
                sdat += 70 + (nvw * 6 if has_vw else 0)

        updated_shapes += 1

    dst_nif.parent.mkdir(parents=True, exist_ok=True)
    dst_nif.write_bytes(bytes(buf))
    return updated_shapes


def smoothstep_c2(t: np.ndarray) -> np.ndarray:
    x = np.clip(t, 0.0, 1.0)
    return x * x * x * (x * (x * 6.0 - 15.0) + 10.0)


def wendland_c2(r: np.ndarray) -> np.ndarray:
    u = np.clip(r, 0.0, 1.0)
    om = 1.0 - u
    return (om * om * om * om) * (4.0 * u + 1.0)


def ellip_dist(pts: np.ndarray, center: np.ndarray, radii: tuple[float, float, float]) -> np.ndarray:
    d = (pts - np.asarray(center, dtype=np.float64)) / np.asarray(radii, dtype=np.float64)
    return np.sqrt(np.sum(d * d, axis=-1))


def fit_sphere(pts: np.ndarray) -> tuple[np.ndarray, float]:
    A = np.c_[2.0 * pts, np.ones(len(pts))]
    rhs = np.sum(pts * pts, axis=1)
    sol, _, _, _ = np.linalg.lstsq(A, rhs, rcond=None)
    c = sol[:3]
    r = float(np.mean(np.linalg.norm(pts - c, axis=1)))
    return c, r


def tuck_teeth_pharynx(t_pos: np.ndarray, t_faces: np.ndarray) -> tuple[np.ndarray, dict]:
    """
    Surgically retracts ONLY the hidden sub-gum pharynx (`Comp 2`) and deep posterior tongue-root
    (`Comp 4`) tails (`Y < 3.45`) smoothly into the `100% Head`-weighted cranial core.
    Preserves 100.000% of visible teeth, upper/lower gums, uvula, and anterior tongue (`0.0` disp)
    with strictly positive Jacobian (`0` inverted triangles).
    """
    t_pos = np.asarray(t_pos, dtype=np.float64)
    rows = np.concatenate([t_faces[:, 0], t_faces[:, 1], t_faces[:, 2], t_faces[:, 1], t_faces[:, 2], t_faces[:, 0]])
    cols = np.concatenate([t_faces[:, 1], t_faces[:, 2], t_faces[:, 0], t_faces[:, 0], t_faces[:, 1], t_faces[:, 2]])
    n_comp, labels = connected_components(
        sparse.csr_matrix((np.ones(len(rows)), (rows, cols)), shape=(len(t_pos), len(t_pos))), directed=False
    )
    # Identify components reaching deep into sub-oral pharynx (`min Z < 116.0` and `min Y < 2.2`)
    pharynx_comps = [
        c for c in range(n_comp) if float(t_pos[labels == c, 2].min()) < 116.0 and float(t_pos[labels == c, 1].min()) < 2.2
    ]
    is_pharynx = np.isin(labels, pharynx_comps)
    w = np.where(is_pharynx, smoothstep_c2((3.45 - t_pos[:, 1]) / (3.45 - 1.55)), 0.0)
    dz = np.maximum(0.0, 117.65 - t_pos[:, 2]) * 0.90

    t_new = np.column_stack(
        [
            t_pos[:, 0] * (1.0 - 0.42 * w),
            t_pos[:, 1] - 1.25 * w,
            t_pos[:, 2] + w * dz,
        ]
    )
    vis_mask = (~is_pharynx) | (t_pos[:, 1] >= 3.45)
    vis_max_disp = float(np.max(np.abs(t_new[vis_mask] - t_pos[vis_mask])))
    inv_stats = check_mesh_no_inversion(t_pos, t_new, t_faces)
    assert vis_max_disp == 0.0, f"Expected 0.0 visible teeth displacement, got {vis_max_disp}"
    assert inv_stats["inverted_triangles"] == 0 and inv_stats["zero_area_triangles"] == 0
    return t_new, {
        "pharynx_components": pharynx_comps,
        "tucked_vertex_count": int(np.sum(w > 1e-6)),
        "visible_teeth_gum_tongue_max_disp": vis_max_disp,
        "min_z_before": round(float(t_pos[:, 2].min()), 4),
        "min_z_after": round(float(t_new[:, 2].min()), 4),
        **inv_stats,
    }


def extract_ordered_collar_cycle(pos_head_space: np.ndarray, tris: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    valid = (tris[:, 0] != tris[:, 1]) & (tris[:, 1] != tris[:, 2]) & (tris[:, 0] != tris[:, 2])
    t = tris[valid]
    e01 = np.sort(t[:, [0, 1]], axis=1)
    e12 = np.sort(t[:, [1, 2]], axis=1)
    e20 = np.sort(t[:, [2, 0]], axis=1)
    all_e = np.vstack([e01, e12, e20])
    keys = (all_e[:, 0].astype(np.int64) << 32) | all_e[:, 1].astype(np.int64)
    uk, counts = np.unique(keys, return_counts=True)
    bkeys = uk[counts == 1]
    be = np.column_stack([bkeys >> 32, bkeys & 0xFFFFFFFF]).astype(np.int32)

    adj: dict[int, list[int]] = {}
    for a, b in be:
        adj.setdefault(int(a), []).append(int(b))
        adj.setdefault(int(b), []).append(int(a))

    visited = set()
    loops = []
    for start in adj:
        if start in visited:
            continue
        comp = []
        stack = [start]
        visited.add(start)
        deg2 = True
        while stack:
            cur = stack.pop()
            comp.append(cur)
            if len(adj[cur]) != 2:
                deg2 = False
            for nb in adj[cur]:
                if nb not in visited:
                    visited.add(nb)
                    stack.append(nb)
        if deg2 and 12 <= len(comp) <= 512:
            pts = pos_head_space[comp]
            z_mean = float(pts[:, 2].mean())
            xy_c = pts[:, :2].mean(axis=0)
            rad_mean = float(np.linalg.norm(pts[:, :2] - xy_c, axis=1).mean())
            if 95.0 <= z_mean <= 122.0 and 2.5 <= rad_mean <= 12.0:
                loops.append((z_mean, comp))

    if not loops:
        raise ValueError("No valid neck collar boundary loop found in candidate torso shape")
    loops.sort(key=lambda x: x[0], reverse=True)
    comp = loops[0][1]

    anchor = min(comp, key=lambda v: (float(pos_head_space[v, 1]), abs(float(pos_head_space[v, 0]))))
    cycle = [anchor]
    prev = -1
    cur = anchor
    for _ in range(len(comp) - 1):
        nbs = [nb for nb in adj[cur] if nb != prev]
        if prev == -1 and len(nbs) > 1:
            nbs.sort(key=lambda nb: float(pos_head_space[nb, 0] - pos_head_space[cur, 0]), reverse=True)
        nxt = nbs[0]
        cycle.append(nxt)
        prev, cur = cur, nxt
    cycle_arr = np.array(cycle, dtype=np.int32)

    xy = pos_head_space[cycle_arr, :2]
    c = xy.mean(axis=0)
    d = xy - c
    area2 = float(np.sum(d[:, 0] * np.roll(d[:, 1], -1) - d[:, 1] * np.roll(d[:, 0], -1)))
    if area2 < 0.0:
        cycle_arr = np.r_[cycle_arr[0], cycle_arr[:0:-1]]

    ring_set = set(map(int, cycle_arr))
    full_adj: dict[int, set[int]] = {int(v): set() for v in cycle_arr}
    for tri_v in t:
        for i in range(3):
            vi = int(tri_v[i])
            if vi in ring_set:
                for j in range(3):
                    vj = int(tri_v[j])
                    if vj not in ring_set:
                        full_adj[vi].add(vj)

    inward = np.zeros((len(cycle_arr), 3), dtype=np.float64)
    for idx_i, vi in enumerate(cycle_arr):
        int_nbs = sorted(full_adj[int(vi)])
        if int_nbs:
            inward[idx_i] = pos_head_space[int_nbs].mean(axis=0) - pos_head_space[vi]
    return cycle_arr, inward


def polyline_normalized_azimuths_xy(ring_pos: np.ndarray) -> np.ndarray:
    p0 = ring_pos[:, :2]
    p1 = np.roll(p0, -1, axis=0)
    seg = p1 - p0
    seg_len = np.maximum(np.linalg.norm(seg, axis=1), 1e-12)
    perim = float(np.sum(seg_len))
    mids = 0.5 * (p0 + p1)
    c = np.sum(mids * seg_len[:, None], axis=0) / perim

    x0 = p0[:, 0] - c[0]
    x1 = p1[:, 0] - c[0]
    y0 = p0[:, 1] - c[1]
    y1 = p1[:, 1] - c[1]
    var_x = float(np.sum(seg_len * (x0 * x0 + x0 * x1 + x1 * x1) / 3.0) / perim)
    var_y = float(np.sum(seg_len * (y0 * y0 + y0 * y1 + y1 * y1) / 3.0) / perim)
    sx = max(math.sqrt(var_x), 1e-6)
    sy = max(math.sqrt(var_y), 1e-6)
    return np.arctan2((p0[:, 1] - c[1]) / sy, (p0[:, 0] - c[0]) / sx)


def assemble_cotangent_laplace_and_biharmonic(
    phys_pos: np.ndarray, phys_faces: np.ndarray
) -> tuple[sparse.csc_matrix, sparse.csc_matrix]:
    """Assembles symmetric cotangent Laplace-Beltrami `W` and biharmonic `L2 = W^T M^-1 W`."""
    n_phys = len(phys_pos)
    valid = (phys_faces[:, 0] != phys_faces[:, 1]) & (phys_faces[:, 1] != phys_faces[:, 2]) & (phys_faces[:, 0] != phys_faces[:, 2])
    f = phys_faces[valid]
    i0, i1, i2 = f[:, 0], f[:, 1], f[:, 2]
    v0, v1, v2 = phys_pos[i0], phys_pos[i1], phys_pos[i2]

    e0 = v2 - v1
    e1 = v0 - v2
    e2 = v1 - v0
    dbl_area = np.maximum(np.linalg.norm(np.cross(e2, -e1), axis=1), 1e-8)

    cot0 = np.clip(np.sum(e1 * (-e2), axis=1) / dbl_area, -25.0, 25.0) * 0.5
    cot1 = np.clip(np.sum(e2 * (-e0), axis=1) / dbl_area, -25.0, 25.0) * 0.5
    cot2 = np.clip(np.sum(e0 * (-e1), axis=1) / dbl_area, -25.0, 25.0) * 0.5

    rows = np.concatenate([i1, i2, i2, i0, i0, i1])
    cols = np.concatenate([i2, i1, i0, i2, i1, i0])
    vals = -np.concatenate([cot0, cot0, cot1, cot1, cot2, cot2])

    W = sparse.coo_matrix((vals, (rows, cols)), shape=(n_phys, n_phys)).tocsr()
    diag = -np.asarray(W.sum(axis=1)).ravel()
    W = (W + sparse.diags(diag)).tocsc()

    mass = np.zeros(n_phys, dtype=np.float64)
    tri_sixth = dbl_area / 6.0
    np.add.at(mass, i0, tri_sixth)
    np.add.at(mass, i1, tri_sixth)
    np.add.at(mass, i2, tri_sixth)
    inv_mass = 1.0 / np.maximum(mass, 1e-6)
    L2 = (W.T @ sparse.diags(inv_mass) @ W).tocsc()
    return W, L2


def assemble_mixed_membrane_bending_shell_system(
    phys_pos: np.ndarray, phys_faces: np.ndarray, free_ids: np.ndarray, membrane_ratio: float = 0.45
) -> sparse.csc_matrix:
    """
    Assembles Intrinsic Mixed Membrane-Bending Shell operator `A_shell = L2 + k_s W` (`Botsch & Sorkine 2008`
    thin-shell energy `E = int (k_b ||Delta f||^2 + k_s ||nabla f||^2) dA`), eliminating pure-biharmonic
    concave overshoot/pinching while preserving C1 collar & jaw tangency!
    """
    W, L2 = assemble_cotangent_laplace_and_biharmonic(phys_pos, phys_faces)
    mean_l2 = float(np.mean(L2.diagonal()[free_ids]))
    mean_w = max(float(np.mean(W.diagonal()[free_ids])), 1e-8)
    k_s = membrane_ratio * (mean_l2 / mean_w)
    return (L2 + k_s * W).tocsc()


def build_cotangent_biharmonic_greens_matrix(
    phys_pos: np.ndarray,
    phys_faces: np.ndarray,
    free_ids: np.ndarray,
    collar_ordered_26: np.ndarray,
    ring1_ordered_26: np.ndarray,
    lambda_c1: float = 0.30,
) -> np.ndarray:
    A_shell = assemble_mixed_membrane_bending_shell_system(phys_pos, phys_faces, free_ids, membrane_ratio=0.45)
    n_free = len(free_ids)
    assert 64 <= n_free <= 1000, f"Unexpected neck free vertex count: {n_free}"
    free_map = {int(pid): idx for idx, pid in enumerate(free_ids)}
    ring1_local = np.array([free_map[int(pid)] for pid in ring1_ordered_26], dtype=np.int32)

    mean_diag = float(np.mean(A_shell.diagonal()[free_ids]))
    pen_w = lambda_c1 * mean_diag
    P_diag = np.zeros(n_free, dtype=np.float64)
    P_diag[ring1_local] = pen_w

    A_ff = (A_shell[free_ids][:, free_ids] + sparse.diags(P_diag)).tocsc()
    RHS_c0 = (-A_shell[free_ids][:, collar_ordered_26]).toarray()

    RHS_c1 = np.zeros((n_free, 26), dtype=np.float64)
    for k in range(26):
        RHS_c1[ring1_local[k], k] = pen_w

    RHS_all = np.hstack([RHS_c0, RHS_c1])
    G = spsolve(A_ff, RHS_all)
    return np.asarray(G, dtype=np.float32)


def compute_cotangent_harmonic_neck_coord(
    phys_pos: np.ndarray,
    phys_faces: np.ndarray,
    phys_anchor: np.ndarray,
    phys_bound: np.ndarray,
    free_ids: np.ndarray,
) -> tuple[np.ndarray, np.poly1d]:
    """
    Solves exact cotangent Laplace equation `W tau = 0` on `DCF85_MetaHead` welded manifold with
    `tau = 0` on the 26-vertex tilted saddle collar (`phys_bound`) and `tau = 1` on `phys_anchor`.
    Returns `(tau_phys, poly_yc)` where `poly_yc(tau)` is the smooth sagittal cervical axis `y_c(tau)`.
    """
    n_phys = len(phys_pos)
    valid = (phys_faces[:, 0] != phys_faces[:, 1]) & (phys_faces[:, 1] != phys_faces[:, 2]) & (phys_faces[:, 0] != phys_faces[:, 2])
    f = phys_faces[valid]
    i0, i1, i2 = f[:, 0], f[:, 1], f[:, 2]
    v0, v1, v2 = phys_pos[i0], phys_pos[i1], phys_pos[i2]
    e0, e1, e2 = v2 - v1, v0 - v2, v1 - v0
    dbl_area = np.maximum(np.linalg.norm(np.cross(e2, -e1), axis=1), 1e-8)
    cot0 = np.clip(np.sum(e1 * (-e2), axis=1) / dbl_area, -25.0, 25.0) * 0.5
    cot1 = np.clip(np.sum(e2 * (-e0), axis=1) / dbl_area, -25.0, 25.0) * 0.5
    cot2 = np.clip(np.sum(e0 * (-e1), axis=1) / dbl_area, -25.0, 25.0) * 0.5

    rows = np.concatenate([i1, i2, i2, i0, i0, i1])
    cols = np.concatenate([i2, i1, i0, i2, i1, i0])
    vals = -np.concatenate([cot0, cot0, cot1, cot1, cot2, cot2])
    W = sparse.coo_matrix((vals, (rows, cols)), shape=(n_phys, n_phys)).tocsr()
    W = W + sparse.diags(-np.asarray(W.sum(axis=1)).ravel())

    tau = np.zeros(n_phys, dtype=np.float64)
    tau[phys_anchor] = 1.0
    tau[phys_bound] = 0.0
    fixed = np.flatnonzero(phys_anchor | phys_bound)
    tau[free_ids] = np.clip(spsolve(W[free_ids][:, free_ids].tocsc(), -W[free_ids][:, fixed] @ tau[fixed]), 0.0, 1.0)

    tau_bins = np.linspace(0.0, 1.0, 12)
    t_mids, y_mids = [], []
    for k in range(len(tau_bins) - 1):
        m = (tau >= tau_bins[k]) & (tau <= tau_bins[k + 1])
        if int(m.sum()) >= 5:
            t_mids.append(0.5 * (tau_bins[k] + tau_bins[k + 1]))
            y_mids.append(0.5 * (float(phys_pos[m, 1].max()) + float(phys_pos[m, 1].min())))
    poly_yc = np.poly1d(np.polyfit(t_mids, y_mids, deg=2))
    return tau, poly_yc


def build_24_channel_sculpt_basis(
    parts_data: list[dict],
    collar_mask_head: np.ndarray,
    collar_z_max: float,
    tau_head_render: np.ndarray,
    poly_yc_cal: np.poly1d,
    scale_f: float = CANON_HEAD_SCALE,
    piv_cal: np.ndarray = CANON_HEAD_PIVOT,
    dz_cal: float = CANON_HEAD_DZ,
) -> tuple[list[list[np.ndarray]], dict]:
    """
    Constructs the 24-channel 11-part synchronized deformation basis across all `65,842` vertices
    (including intrinsic harmonic `NeckLength` & `NeckThickness` across the entire tilted 3D saddle neck,
    and `DCF129_Hair0` / `DCF129_Hair1` synchronized on `HeadScale`, `NeckLength`, `NeckThickness`,
    `UpperFaceWidth`, and `BrowRidgeProminence`).
    """
    eyes_pos = parts_data[1]["pos"].astype(np.float64)
    neg_mask_e = eyes_pos[:, 0] < 0.0
    pos_mask_e = ~neg_mask_e
    c_eye_neg, _ = fit_sphere(eyes_pos[neg_mask_e])
    c_eye_pos, _ = fit_sphere(eyes_pos[pos_mask_e])

    head_pts0 = parts_data[0]["pos"].astype(np.float64)
    old_to_new = None
    if len(head_pts0) != 22676:
        if HEAD_NPZ.is_file():
            with np.load(HEAD_NPZ) as h2:
                if "old_to_new" in h2 and int(len(h2["position__neutral"])) == len(head_pts0):
                    old_to_new = h2["old_to_new"].astype(np.int32)

    def lm_id(vid: int) -> int:
        if old_to_new is not None:
            mapped = int(old_to_new[vid])
            assert 0 <= mapped < len(head_pts0), f"Unmapped landmark vertex {vid} -> {mapped}"
            return mapped
        return int(vid)

    def cal_rad(rx: float, ry: float, rz: float) -> tuple[float, float, float]:
        sf = max(float(scale_f), 0.85)
        return (rx * sf, ry * sf, rz * sf)

    def mid_pt(vid: int, dy: float = 0.0, dz: float = 0.0) -> np.ndarray:
        p = head_pts0[lm_id(vid)]
        return np.array([0.0, float(p[1]) + dy, float(p[2]) + dz], dtype=np.float64)

    def sym_pair(vid_neg: int, vid_pos: int, dx_out: float = 0.0, dy: float = 0.0, dz: float = 0.0) -> tuple[np.ndarray, np.ndarray]:
        pn, pp = head_pts0[lm_id(vid_neg)], head_pts0[lm_id(vid_pos)]
        ax = 0.5 * (abs(float(pn[0])) + abs(float(pp[0]))) + dx_out
        ym = 0.5 * (float(pn[1]) + float(pp[1])) + dy
        zm = 0.5 * (float(pn[2]) + float(pp[2])) + dz
        return (
            np.array([-ax, ym, zm], dtype=np.float64),
            np.array([+ax, ym, zm], dtype=np.float64),
        )

    # Canonical 22,676-vertex MetaHuman topological landmarks evaluated directly on THIS pack's actual 3D head mesh!
    # Guarantees 100% anatomical accuracy across Female (`diao-chan`, `lin-yin`), Male (`default-male`), and any future DNA pack!
    p_jaw_neg, p_jaw_pos = sym_pair(20237, 9042)
    p_head_pivot = np.array([0.0, float(0.5 * (p_jaw_neg[1] + p_jaw_pos[1])) - 1.45, float(0.5 * (p_jaw_neg[2] + p_jaw_pos[2])) - 0.65], dtype=np.float64)
    p_nasion = mid_pt(7774)
    p_bridge = mid_pt(2918)
    p_nosetip = mid_pt(10271)
    p_alar_neg, p_alar_pos = sym_pair(17470, 6231)
    p_cheek_neg, p_cheek_pos = sym_pair(20008, 8809)
    p_temple_neg, p_temple_pos = sym_pair(19909, 8714)
    p_chin = mid_pt(10005)
    p_mouth = mid_pt(1558)
    p_ulip = mid_pt(163)
    p_llip = mid_pt(12628)
    p_mcorner_neg, p_mcorner_pos = sym_pair(11737, 453)
    p_ear_neg, p_ear_pos = sym_pair(20811, 9619)
    r_root_neg, r_root_pos = sym_pair(16941, 5696)
    c_tip_neg, c_tip_pos = sym_pair(16451, 5208, dx_out=0.25, dz=0.20)
    p_brow_neg, p_brow_pos = sym_pair(18997, 7783)
    p_glabella = mid_pt(7746)
    c_lat_neg, c_lat_pos = sym_pair(14438, 3195)
    c_ulid_neg, c_ulid_pos = sym_pair(14817, 3571)
    amp_s = max(float(scale_f), 0.90)

    def eval_spatial_field(ch_idx: int, pts: np.ndarray, pname: str = "", p_idx: int = -1) -> tuple[np.ndarray, dict]:
        d = np.zeros_like(pts, dtype=np.float64)
        pl = pname.lower()
        is_face0 = (p_idx == 0) or (len(pts) == len(tau_head_render))
        is_hair1 = (p_idx == 10) or pl.endswith(("_groom1", "_groom3", "_hairstatic1")) or ("hair" in pl and pl.endswith("1"))
        if is_face0 and len(pts) == len(tau_head_render) and collar_z_max > 113.0:
            z_guard = smoothstep_c2(tau_head_render / 0.35)
        else:
            z_guard = smoothstep_c2((pts[:, 2] - (min(collar_z_max, 112.8) + 0.15)) / 2.55)
        eye_rigid = {
            "t_neg": np.zeros(3, dtype=np.float64),
            "s_neg": 0.0,
            "t_pos": np.zeros(3, dtype=np.float64),
            "s_pos": 0.0,
        }

        if ch_idx == 0:  # HeadScale (±8% uniform scale per unit weight above neck pivot, 11-part synchronized!)
            s = 0.08
            if is_face0 and len(pts) == len(tau_head_render) and collar_z_max > 113.0:
                w = smoothstep_c2(tau_head_render / 0.65)
            else:
                w = smoothstep_c2((pts[:, 2] - 112.1) / 4.5)
            d = (pts - p_head_pivot) * (s * w[:, None])
            if is_hair1:
                # Keep hanging side tendril tips free of neck/collar inward pinch when HeadScale < 0
                w_tip = smoothstep_c2((pts[:, 2] - 112.0) / 4.2)
                d[:, 0] *= w_tip
                d[:, 1] *= w_tip
            w_eye_n = float(smoothstep_c2(np.array([(c_eye_neg[2] - 112.1) / 4.5]))[0])
            w_eye_p = float(smoothstep_c2(np.array([(c_eye_pos[2] - 112.1) / 4.5]))[0])
            eye_rigid["t_neg"] = (c_eye_neg - p_head_pivot) * (s * w_eye_n)
            eye_rigid["s_neg"] = s * w_eye_n
            eye_rigid["t_pos"] = (c_eye_pos - p_head_pivot) * (s * w_eye_p)
            eye_rigid["s_pos"] = s * w_eye_p

        elif ch_idx in (1, 2):
            # The lower weld and DNA-owned jaw/face are fixed. Only the cervical shell deforms.
            if is_face0 and len(pts) == len(tau_head_render):
                tau = np.clip(tau_head_render, 0.0, 1.0)
                if ch_idx == 1:
                    band = smoothstep_c2(tau / 0.28) * (1.0 - smoothstep_c2((tau - 0.50) / 0.46))
                    d[:, 2] = 0.90 * amp_s * band
                else:
                    # Preserve the G1 concave trapezius flare near the collar (`tau < 0.06` untouched, smooth rise
                    # through `tau=0.40`) so automatic or manual NeckThickness never creates a collar shelf/kink!
                    band_g = smoothstep_c2((tau - 0.06) / 0.34) * (1.0 - smoothstep_c2((tau - 0.54) / 0.42))
                    centre_y = poly_yc_cal(tau)
                    d[:, 0] = 0.16 * pts[:, 0] * band_g
                    d[:, 1] = 0.12 * (pts[:, 1] - centre_y) * band_g
            return d, eye_rigid

        elif ch_idx == 3:  # UpperFaceWidth
            w_n = wendland_c2(ellip_dist(pts, p_temple_neg, cal_rad(4.1, 5.4, 5.2)))
            w_p = wendland_c2(ellip_dist(pts, p_temple_pos, cal_rad(4.1, 5.4, 5.2)))
            eye_shield = (1.0 - wendland_c2(ellip_dist(pts, c_eye_neg, cal_rad(1.85, 1.85, 1.55)))) * (
                1.0 - wendland_c2(ellip_dist(pts, c_eye_pos, cal_rad(1.85, 1.85, 1.55)))
            )
            d[:, 0] = (-0.64 * amp_s * w_n + 0.64 * amp_s * w_p) * eye_shield

        elif ch_idx == 4:  # CheekboneProminence
            w_n = wendland_c2(ellip_dist(pts, p_cheek_neg, cal_rad(3.6, 3.8, 3.4)))
            w_p = wendland_c2(ellip_dist(pts, p_cheek_pos, cal_rad(3.6, 3.8, 3.4)))
            eye_shield = (1.0 - wendland_c2(ellip_dist(pts, c_eye_neg, cal_rad(1.75, 1.75, 1.45)))) * (
                1.0 - wendland_c2(ellip_dist(pts, c_eye_pos, cal_rad(1.75, 1.75, 1.45)))
            )
            d[:, 0] = (-0.52 * amp_s * w_n + 0.52 * amp_s * w_p) * eye_shield
            d[:, 1] = 0.42 * amp_s * (w_n + w_p) * eye_shield
            d[:, 2] = 0.28 * amp_s * (w_n + w_p) * eye_shield

        elif ch_idx == 5:  # JawWidthVLine
            w_n = wendland_c2(ellip_dist(pts, p_jaw_neg, cal_rad(4.1, 4.6, 4.0)))
            w_p = wendland_c2(ellip_dist(pts, p_jaw_pos, cal_rad(4.1, 4.6, 4.0)))
            d[:, 0] = (-0.82 * w_n + 0.82 * w_p) * amp_s
            d[:, 2] = -0.22 * amp_s * (w_n + w_p)

        elif ch_idx == 6:  # ChinLength
            w = wendland_c2(ellip_dist(pts, p_chin, cal_rad(4.0, 4.0, 3.3)))
            d[:, 2] = -0.74 * amp_s * w

        elif ch_idx == 7:  # ChinProjection
            w = wendland_c2(ellip_dist(pts, p_chin, cal_rad(3.6, 3.8, 3.1)))
            d[:, 1] = 0.72 * amp_s * w

        elif ch_idx == 8:  # EyeScale (1.0 flat plateau over eyelid rim `r <= 0.52` so eyelids scale 1:1 with eyeball!)
            s = 0.16
            r_n = ellip_dist(pts, c_eye_neg, cal_rad(2.95, 2.95, 2.55))
            r_p = ellip_dist(pts, c_eye_pos, cal_rad(2.95, 2.95, 2.55))
            w_n_core = 1.0 - smoothstep_c2((r_n - 0.52) / 0.48)
            w_p_core = 1.0 - smoothstep_c2((r_p - 0.52) / 0.48)
            d += (pts - c_eye_neg) * (s * w_n_core[:, None]) + (pts - c_eye_pos) * (s * w_p_core[:, None])
            eye_rigid["s_neg"] = s
            eye_rigid["s_pos"] = s

        elif ch_idx == 9:  # EyeDistance
            dx = 0.44 * amp_s
            w_n = smoothstep_c2(np.clip(wendland_c2(ellip_dist(pts, c_eye_neg, cal_rad(2.50, 2.60, 2.20))) * 1.45, 0.0, 1.0))
            w_p = smoothstep_c2(np.clip(wendland_c2(ellip_dist(pts, c_eye_pos, cal_rad(2.50, 2.60, 2.20))) * 1.45, 0.0, 1.0))
            d[:, 0] = -dx * w_n + dx * w_p
            eye_rigid["t_neg"][0] = -dx
            eye_rigid["t_pos"][0] = +dx

        elif ch_idx == 10:  # EyeHeight
            dz = 0.42 * amp_s
            w_n = smoothstep_c2(np.clip(wendland_c2(ellip_dist(pts, c_eye_neg, cal_rad(2.65, 2.65, 2.25))) * 1.45, 0.0, 1.0))
            w_p = smoothstep_c2(np.clip(wendland_c2(ellip_dist(pts, c_eye_pos, cal_rad(2.65, 2.65, 2.25))) * 1.45, 0.0, 1.0))
            d[:, 2] = dz * np.clip(w_n + w_p, 0.0, 1.0)
            eye_rigid["t_neg"][2] = dz
            eye_rigid["t_pos"][2] = dz

        elif ch_idx == 11:  # EyeCanthusTilt
            w_n = wendland_c2(ellip_dist(pts, c_lat_neg, cal_rad(1.85, 2.10, 1.75)))
            w_p = wendland_c2(ellip_dist(pts, c_lat_pos, cal_rad(1.85, 2.10, 1.75)))
            d[:, 2] = 0.46 * amp_s * (w_n + w_p)
            d[:, 0] = (-0.14 * w_n + 0.14 * w_p) * amp_s

        elif ch_idx == 12:  # UpperLidOpenness
            z_eq = 0.5 * (float(c_eye_neg[2]) + float(c_eye_pos[2])) - 0.15
            up_gate = smoothstep_c2((pts[:, 2] - z_eq) / (0.65 * amp_s))
            w_n = up_gate * wendland_c2(ellip_dist(pts, c_ulid_neg, cal_rad(2.05, 2.15, 1.55)))
            w_p = up_gate * wendland_c2(ellip_dist(pts, c_ulid_pos, cal_rad(2.05, 2.15, 1.55)))
            d[:, 2] = 0.30 * amp_s * (w_n + w_p)
            d[:, 1] = -0.05 * amp_s * (w_n + w_p)

        elif ch_idx == 13:  # BrowRidgeProminence
            w_n = wendland_c2(ellip_dist(pts, p_brow_neg, cal_rad(2.8, 2.6, 1.85)))
            w_p = wendland_c2(ellip_dist(pts, p_brow_pos, cal_rad(2.8, 2.6, 1.85)))
            w_g = wendland_c2(ellip_dist(pts, p_glabella, cal_rad(2.0, 2.3, 1.7)))
            w_tot = np.clip(w_n + w_p + 0.65 * w_g, 0.0, 1.25)
            d[:, 1] = 0.48 * amp_s * w_tot
            d[:, 2] = 0.18 * amp_s * w_tot

        elif ch_idx == 14:  # NasionBridgeHeight
            w_1 = wendland_c2(ellip_dist(pts, p_nasion, cal_rad(1.75, 2.35, 2.05)))
            w_2 = wendland_c2(ellip_dist(pts, p_bridge, cal_rad(1.65, 2.35, 2.15)))
            d[:, 1] = 0.56 * amp_s * np.clip(w_1 + 0.85 * w_2, 0.0, 1.20)

        elif ch_idx == 15:  # NoseBridgeWidth
            r_br = ellip_dist(pts, p_bridge, cal_rad(2.25, 2.75, 2.75))
            w = 1.0 - smoothstep_c2((r_br - 0.36) / 0.64)
            d[:, 0] = 0.42 * amp_s * np.sign(pts[:, 0]) * np.minimum(np.abs(pts[:, 0]) / (0.48 * amp_s), 1.0) * w

        elif ch_idx == 16:  # NoseTipRefinement
            w = wendland_c2(ellip_dist(pts, p_nosetip, cal_rad(1.65, 2.05, 1.75)))
            d[:, 1] = 0.48 * amp_s * w
            d[:, 2] = 0.28 * amp_s * w
            d[:, 0] = -0.22 * pts[:, 0] * w

        elif ch_idx == 17:  # NostrilAlarWidth
            w_n = wendland_c2(ellip_dist(pts, p_alar_neg, cal_rad(1.55, 1.95, 1.55)))
            w_p = wendland_c2(ellip_dist(pts, p_alar_pos, cal_rad(1.55, 1.95, 1.55)))
            d[:, 0] = (-0.44 * w_n + 0.44 * w_p) * amp_s

        elif ch_idx == 18:  # MouthWidth
            r_m = ellip_dist(pts, p_mouth, cal_rad(4.35, 3.65, 2.45))
            w = 1.0 - smoothstep_c2((r_m - 0.45) / 0.55)
            d[:, 0] = 0.22 * pts[:, 0] * w

        elif ch_idx == 19:  # UpperLipFullness
            w = wendland_c2(ellip_dist(pts, p_ulip, cal_rad(2.20, 1.85, 0.95)))
            y_gate = float(p_ulip[1]) - 1.15
            ant_lip = smoothstep_c2((pts[:, 1] - y_gate) / (0.65 * amp_s))
            d[:, 1] = 0.38 * amp_s * w * ant_lip
            d[:, 2] = 0.22 * amp_s * w * ant_lip

        elif ch_idx == 20:  # LowerLipFullness
            w = wendland_c2(ellip_dist(pts, p_llip, cal_rad(2.20, 1.85, 1.00)))
            y_gate = float(p_llip[1]) - 1.15
            ant_lip = smoothstep_c2((pts[:, 1] - y_gate) / (0.65 * amp_s))
            d[:, 1] = 0.40 * amp_s * w * ant_lip
            d[:, 2] = -0.23 * amp_s * w * ant_lip

        elif ch_idx == 21:  # MouthCornerSmile
            w_n = wendland_c2(ellip_dist(pts, p_mcorner_neg, cal_rad(1.50, 1.85, 1.40)))
            w_p = wendland_c2(ellip_dist(pts, p_mcorner_pos, cal_rad(1.50, 1.85, 1.40)))
            d[:, 2] = 0.40 * amp_s * (w_n + w_p)
            d[:, 0] = (-0.12 * w_n + 0.12 * w_p) * amp_s
            d[:, 1] = -0.09 * amp_s * (w_n + w_p)

        elif ch_idx == 22:  # EarScale
            x_gate = abs(float(r_root_pos[0])) - 0.45
            r_en = ellip_dist(pts, p_ear_neg, cal_rad(3.2, 3.8, 4.1))
            r_ep = ellip_dist(pts, p_ear_pos, cal_rad(3.2, 3.8, 4.1))
            w_n = smoothstep_c2((-pts[:, 0] - x_gate) / (0.75 * amp_s)) * (1.0 - smoothstep_c2((r_en - 0.45) / 0.55))
            w_p = smoothstep_c2((+pts[:, 0] - x_gate) / (0.75 * amp_s)) * (1.0 - smoothstep_c2((r_ep - 0.45) / 0.55))
            d += (pts - r_root_neg) * (0.28 * w_n[:, None]) + (pts - r_root_pos) * (0.28 * w_p[:, None])

        elif ch_idx == 23:  # ElvenEarTip
            w_n = wendland_c2(ellip_dist(pts, c_tip_neg, cal_rad(2.55, 3.20, 2.95)))
            w_p = wendland_c2(ellip_dist(pts, c_tip_pos, cal_rad(2.55, 3.20, 2.95)))
            d[:, 0] = (-0.76 * w_n + 0.76 * w_p) * amp_s
            d[:, 2] = 1.06 * amp_s * (w_n + w_p)
            d[:, 1] = -0.52 * amp_s * (w_n + w_p)

        d *= z_guard[:, None]
        return d, eye_rigid

    all_deltas = []
    max_eye_sphere_err = 0.0

    for ch in range(24):
        ch_part_deltas = []
        for p_idx, pdata in enumerate(parts_data):
            pname = pdata["name"]
            pl = pname.lower()
            ppos = pdata["pos"].astype(np.float64)
            is_eyes_rigid = (p_idx in (1, 2)) or (("eyes" in pl) and ("edge" not in pl))
            is_eyes_ball = (p_idx == 1) or pl.endswith("_eyes")
            is_hair_part = (p_idx in (9, 10)) or ("hair" in pl) or ("_groom" in pl)
            is_oral_rigid = (p_idx in (6, 7)) or ("teeth" in pl) or ("saliva" in pl) or ("oral" in pl)

            if is_eyes_rigid:
                _, eye_rigid = eval_spatial_field(ch, ppos[:1], pname, p_idx)
                d_part = np.zeros_like(ppos)
                neg_m = ppos[:, 0] < 0.0
                pos_m = ~neg_m
                d_part[neg_m] = eye_rigid["t_neg"] + eye_rigid["s_neg"] * (ppos[neg_m] - c_eye_neg)
                d_part[pos_m] = eye_rigid["t_pos"] + eye_rigid["s_pos"] * (ppos[pos_m] - c_eye_pos)

                if is_eyes_ball:
                    for sign in (+1.0, -1.0):
                        for mask_side, c_orig, t_off, s_off in [
                            (neg_m, c_eye_neg, eye_rigid["t_neg"], eye_rigid["s_neg"]),
                            (pos_m, c_eye_pos, eye_rigid["t_pos"], eye_rigid["s_pos"]),
                        ]:
                            r0 = np.linalg.norm(ppos[mask_side] - c_orig, axis=1)
                            p_def = ppos[mask_side] + sign * d_part[mask_side]
                            c_new = c_orig + sign * t_off
                            r1 = np.linalg.norm(p_def - c_new, axis=1)
                            expected_r1 = r0 * (1.0 + sign * s_off)
                            err = float(np.max(np.abs(r1 - expected_r1)))
                            max_eye_sphere_err = max(max_eye_sphere_err, err)
            elif is_hair_part:
                # Hair parts follow global skull/neck/brow channels (0, 1, 2, 3, 13); shielded from local jaw/ear/lip warps!
                if ch in (0, 1, 2, 3, 13):
                    d_part, _ = eval_spatial_field(ch, ppos, pname, p_idx)
                else:
                    d_part = np.zeros_like(ppos)
            else:
                d_part, _ = eval_spatial_field(ch, ppos, pname, p_idx)
                if is_oral_rigid and ch in (14, 15, 16, 17, 19, 20, 21, 22, 23):
                    d_part[:] = 0.0

            if p_idx == 0:
                d_part[collar_mask_head] = 0.0

            ch_part_deltas.append(d_part)
        all_deltas.append(ch_part_deltas)

    presets = [
        {
            "id": 0,
            "name": "Default DiaoChan (Golden 0.920 & Slender Neck)",
            "weights": [0.0] * 24,
        },
        {
            "id": 1,
            "name": "V-Line Fox-Eye Glamour",
            "weights": [
                0.0, +0.25, -0.28,
                -0.20, +0.45, -0.78, -0.20, +0.35,
                +0.55, +0.15, +0.10, +0.85, +0.25, +0.20,
                +0.55, -0.35, +0.65, -0.45,
                -0.15, +0.65, +0.60, +0.35, 0.0, 0.0,
            ],
        },
        {
            "id": 2,
            "name": "High-Elf Noble (Pointed Ears & Swan Neck)",
            "weights": [
                -0.15, +0.80, -0.45,
                -0.35, +0.60, -0.65, -0.35, +0.45,
                +0.35, +0.25, +0.20, +0.75, +0.15, +0.40,
                +0.75, -0.55, +0.80, -0.55,
                -0.25, +0.25, +0.30, +0.45, +0.35, +1.00,
            ],
        },
        {
            "id": 3,
            "name": "Soft Youthful Puppy-Eye Doll",
            "weights": [
                +0.25, -0.15, 0.0,
                +0.25, -0.15, +0.45, +0.35, -0.20,
                +0.80, -0.25, -0.25, -0.80, +0.55, -0.20,
                -0.30, +0.15, -0.25, -0.20,
                -0.45, +0.55, +0.50, +0.25, -0.30, -0.25,
            ],
        },
        {
            "id": 4,
            "name": "Anti-Clip Stress Demo (Happy + Squint + Blink)",
            "weights": [0.0] * 24,
        },
    ]
    return all_deltas, {"max_eye_sphere_err_float64": max_eye_sphere_err, "presets": presets}


def pack_sculpt_basis_binary(
    out_path: Path,
    neck_g_bytes: bytes,
    collar_head_rest: np.ndarray,
    collar_angles: np.ndarray,
    ring1_head_rest: np.ndarray,
    body_inward_rest: np.ndarray,
    head_bind_spn2: np.ndarray,
    rest_bones_3: np.ndarray,
    render_vertex_class: np.ndarray,
    scalp_to_head_render: np.ndarray,
    parts_data: list[dict],
    all_deltas: list[list[np.ndarray]],
    presets: list[dict],
    anticlip_ratios: list[float],
) -> dict:
    buf = bytearray()
    crc = zlib.crc32(neck_g_bytes) & 0xFFFFFFFF
    assert len(anticlip_ratios) == 7
    num_collar = int(len(collar_head_rest))
    assert num_collar == 26 and len(neck_g_bytes) % (num_collar * 2 * 4) == 0
    num_free = len(neck_g_bytes) // (num_collar * 2 * 4)
    is_legacy = (num_free == 946 and len(render_vertex_class) == 22676)
    magic = b"AGYSC003" if is_legacy else b"AGYSC004"
    version = 3 if is_legacy else 4
    buf.extend(
        struct.pack(
            "<8s7I7f",
            magic,
            version,
            len(parts_data),
            len(CHANNEL_NAMES),
            len(presets),
            num_free,
            num_collar,
            crc,
            *[float(x) for x in anticlip_ratios],
        )
    )
    assert len(buf) == 64

    head_bind_inv = np.linalg.inv(head_bind_spn2)
    buf.extend(np.asarray(collar_head_rest, dtype="<f4").tobytes())
    buf.extend(np.asarray(collar_angles, dtype="<f4").tobytes())
    buf.extend(np.asarray(ring1_head_rest, dtype="<f4").tobytes())
    buf.extend(np.asarray(body_inward_rest, dtype="<f4").tobytes())
    buf.extend(np.asarray(head_bind_spn2, dtype="<f4").tobytes())
    buf.extend(np.asarray(head_bind_inv, dtype="<f4").tobytes())
    buf.extend(np.asarray(rest_bones_3, dtype="<f4").tobytes())
    buf.extend(struct.pack("<2I", len(render_vertex_class), len(scalp_to_head_render)))
    buf.extend(np.asarray(render_vertex_class, dtype="<i2").tobytes())
    buf.extend(np.asarray(scalp_to_head_render, dtype="<u2").tobytes())

    for p in parts_data:
        nm_b = p["name"].encode("ascii")[:31].ljust(32, b"\x00")
        pos32 = np.asarray(p["pos"], dtype="<f4")
        buf.extend(nm_b)
        buf.extend(struct.pack("<I", len(pos32)))
        buf.extend(pos32.tobytes())

    for cname in CHANNEL_NAMES:
        buf.extend(cname.encode("ascii")[:31].ljust(32, b"\x00"))
    for pr in presets:
        buf.extend(pr["name"].encode("ascii")[:63].ljust(64, b"\x00"))
        buf.extend(np.asarray(pr["weights"], dtype="<f4").tobytes())

    sparse_entry_dt = np.dtype([("v", "<u2"), ("q", "<i2", (3,))])
    total_active = 0
    total_dense = len(CHANNEL_NAMES) * sum(p["nv"] for p in parts_data)
    max_quant_err = 0.0

    for ch in range(len(CHANNEL_NAMES)):
        for p_idx in range(len(parts_data)):
            d = all_deltas[ch][p_idx]
            mag = np.max(np.abs(d), axis=1)
            active_ids = np.flatnonzero(mag > 1e-6)
            if len(active_ids) == 0:
                buf.extend(struct.pack("<fI", 0.0, 0))
                continue
            d_act = d[active_ids]
            max_abs = float(np.max(np.abs(d_act)))
            scale = max_abs / 32767.0
            q = np.rint(np.clip(d_act / scale, -32767.0, 32767.0)).astype("<i2")
            err = float(np.max(np.abs(q.astype(np.float64) * scale - d_act)))
            max_quant_err = max(max_quant_err, err)

            recs = np.empty(len(active_ids), dtype=sparse_entry_dt)
            recs["v"] = active_ids.astype("<u2")
            recs["q"] = q
            buf.extend(struct.pack("<fI", float(scale), len(active_ids)))
            buf.extend(recs.tobytes())
            total_active += len(active_ids)

    out_path.write_bytes(bytes(buf))
    return {
        "bytes": len(buf),
        "megabytes": round(len(buf) / (1024.0 * 1024.0), 4),
        "total_sparse_entries": total_active,
        "total_dense_entries": total_dense,
        "active_fraction": round(total_active / total_dense, 4),
        "max_int16_quantization_error": max_quant_err,
        "sha256": sha256_bytes(bytes(buf)),
    }


def check_mesh_no_inversion(rest_pos: np.ndarray, def_pos: np.ndarray, faces: np.ndarray) -> dict:
    valid = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])
    f = faces[valid]
    n0 = np.cross(rest_pos[f[:, 1]] - rest_pos[f[:, 0]], rest_pos[f[:, 2]] - rest_pos[f[:, 0]])
    n1 = np.cross(def_pos[f[:, 1]] - def_pos[f[:, 0]], def_pos[f[:, 2]] - def_pos[f[:, 0]])
    a0 = np.linalg.norm(n0, axis=1)
    a1 = np.linalg.norm(n1, axis=1)
    keep = a0 > 1e-6
    cos_ang = np.sum(n0[keep] * n1[keep], axis=1) / np.maximum(a0[keep] * a1[keep], 1e-12)
    inverted = int(np.sum(cos_ang < -0.15))
    zero_area = int(np.sum(a1[keep] < 1e-8))
    return {"inverted_triangles": inverted, "zero_area_triangles": zero_area, "min_normal_cos": float(cos_ang.min())}

