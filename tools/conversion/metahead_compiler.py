"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
import json
import struct
import numpy as np

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))

FIT_4X3_DNA_TO_SKYRIM = np.array(
    [
        [-0.78769968, 0.0, 0.0],
        [0.0, 0.0, 0.78769964],
        [0.0, 0.78769967, 0.0],
        [-0.01936679, -1.28972813, -5.71449898],
    ],
    dtype=np.float64,
)

def srgb_to_linear(x: np.ndarray) -> np.ndarray:
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, np.power((x + 0.055) / 1.055, 2.4))


def linear_to_srgb(x: np.ndarray) -> np.ndarray:
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(np.maximum(x, 1e-12), 1.0 / 2.4) - 0.055)


def check_cross_dna_mesh_integrity(
    ref_pos: np.ndarray,
    new_pos: np.ndarray,
    faces: np.ndarray,
    neck_vert_mask: np.ndarray | None = None,
    own_dna_ref_pos: np.ndarray | None = None,
) -> dict:
    """
    Verifies zero triangle inversions across:
      1. Solved shell / transition / neck / collar triangles (`neck_vert_mask` vs `ref_pos`), AND
      2. Anchor face triangles (`~neck_vert_mask` vs `own_dna_ref_pos` if provided, else `ref_pos`),
         so genuine cross-character inner-lip/eyelid-fold angle differences (>90 deg vs DiaoChan)
         are checked against the character's OWN UE5 DNA geometry rather than false-positiving!
    """
    cmp_ref = own_dna_ref_pos if own_dna_ref_pos is not None else ref_pos
    n_cmp = np.cross(cmp_ref[faces[:, 1]] - cmp_ref[faces[:, 0]], cmp_ref[faces[:, 2]] - cmp_ref[faces[:, 0]])
    n0 = np.cross(ref_pos[faces[:, 1]] - ref_pos[faces[:, 0]], ref_pos[faces[:, 2]] - ref_pos[faces[:, 0]])
    n1 = np.cross(new_pos[faces[:, 1]] - new_pos[faces[:, 0]], new_pos[faces[:, 2]] - new_pos[faces[:, 0]])
    a_cmp = np.linalg.norm(n_cmp, axis=1)
    a0 = np.linalg.norm(n0, axis=1)
    a1 = np.linalg.norm(n1, axis=1)

    if neck_vert_mask is not None and own_dna_ref_pos is not None:
        is_shell = neck_vert_mask[faces[:, 0]] | neck_vert_mask[faces[:, 1]] | neck_vert_mask[faces[:, 2]]
        ref_n_each = np.where(is_shell[:, None], n0, n_cmp)
        ref_a_each = np.where(is_shell, a0, a_cmp)
    else:
        ref_n_each = n_cmp
        ref_a_each = a_cmp

    non_sliver = ref_a_each > 1e-4
    cos_ns = np.sum(
        (ref_n_each[non_sliver] / ref_a_each[non_sliver, None]) * (n1[non_sliver] / np.maximum(a1[non_sliver, None], 1e-12)),
        axis=1,
    )
    inv_ns = int(np.sum((a1[non_sliver] <= 1e-8) | (cos_ns <= 0.0)))

    inv_neck = 0
    min_neck_cos = 1.0
    if neck_vert_mask is not None:
        neck_f = (neck_vert_mask[faces[:, 0]] | neck_vert_mask[faces[:, 1]] | neck_vert_mask[faces[:, 2]]) & (a0 > 1e-8)
        if np.any(neck_f):
            cos_nk = np.sum((n0[neck_f] / a0[neck_f, None]) * (n1[neck_f] / np.maximum(a1[neck_f, None], 1e-12)), axis=1)
            inv_neck = int(np.sum((a1[neck_f] <= 1e-10) | (cos_nk <= 0.0)))
            min_neck_cos = float(cos_nk.min())

    return {
        "inverted_non_sliver_triangles": inv_ns,
        "inverted_neck_triangles": inv_neck,
        "min_non_sliver_normal_cos": round(float(cos_ns.min()) if len(cos_ns) else 1.0, 5),
        "min_neck_normal_cos": round(min_neck_cos, 5),
    }


def reduce_box(a: np.ndarray) -> np.ndarray:
    h, w = a.shape[:2]
    assert h % 2 == 0 and w % 2 == 0
    return a.reshape(h // 2, 2, w // 2, 2, *a.shape[2:]).mean(axis=(1, 3))


def build_color_mips(base_rgba: np.ndarray, linear_rgb: bool = True) -> list[np.ndarray]:
    rgb = srgb_to_linear(base_rgba[:, :, :3].astype(np.float32) / 255.0) if linear_rgb else base_rgba[:, :, :3].astype(np.float32) / 255.0
    a = base_rgba[:, :, 3:4].astype(np.float32) / 255.0
    levels = [base_rgba.copy()]
    while rgb.shape[0] > 1:
        rgb = reduce_box(rgb)
        a = reduce_box(a)
        rgb_u8 = np.rint(np.clip(linear_to_srgb(rgb) if linear_rgb else rgb, 0.0, 1.0) * 255.0).astype(np.uint8)
        a_u8 = np.rint(np.clip(a, 0.0, 1.0) * 255.0).astype(np.uint8)
        levels.append(np.concatenate([rgb_u8, a_u8], axis=2))
    return levels


def build_normal_gloss_mips(base_rgba: np.ndarray) -> list[np.ndarray]:
    n = base_rgba[:, :, :3].astype(np.float32) / 255.0 * 2.0 - 1.0
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
    a = base_rgba[:, :, 3:4].astype(np.float32) / 255.0
    levels = [
        np.concatenate(
            [
                np.rint(np.clip((n * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8),
                np.rint(np.clip(a * 255.0, 0.0, 255.0)).astype(np.uint8),
            ],
            axis=2,
        )
    ]
    while n.shape[0] > 1:
        n = reduce_box(n)
        n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
        a = reduce_box(a)
        levels.append(
            np.concatenate(
                [
                    np.rint(np.clip((n * 0.5 + 0.5) * 255.0, 0.0, 255.0)).astype(np.uint8),
                    np.rint(np.clip(a * 255.0, 0.0, 255.0)).astype(np.uint8),
                ],
                axis=2,
            )
        )
    return levels


def read_agymesh(path: Path) -> dict:
    b = path.read_bytes()
    assert b[:8] == b"AGYMESH1", f"Unexpected AGYMESH header in {path}"
    ver, mi, nv, nuv, nnrm, nlay, nfaces, ntris, max_inf, nbt = struct.unpack_from("<10I", b, 8)
    off = 48
    pos = np.frombuffer(b, dtype="<f4", count=nv * 3, offset=off).reshape(nv, 3).copy()
    off += nv * 12
    uv = np.frombuffer(b, dtype="<f4", count=nuv * 2, offset=off).reshape(nuv, 2).copy()
    off += nuv * 8
    nrm = np.frombuffer(b, dtype="<f4", count=nnrm * 3, offset=off).reshape(nnrm, 3).copy()
    off += nnrm * 12
    lpos = np.frombuffer(b, dtype="<u4", count=nlay, offset=off).copy()
    off += nlay * 4
    luv = np.frombuffer(b, dtype="<u4", count=nlay, offset=off).copy()
    off += nlay * 4
    lnrm = np.frombuffer(b, dtype="<u4", count=nlay, offset=off).copy()
    off += nlay * 4
    tris = np.frombuffer(b, dtype="<u4", count=ntris * 3, offset=off).reshape(ntris, 3).copy()
    return {
        "mi": mi,
        "nv": nv,
        "nuv": nuv,
        "nlay": nlay,
        "ntris": ntris,
        "pos": pos,
        "uv": uv,
        "nrm": nrm,
        "lpos": lpos,
        "luv": luv,
        "lnrm": lnrm,
        "tris": tris,
    }


def load_compiled_dna_skyrim_meshes(agydna_dir: Path, binding=None) -> tuple[dict[str, dict], list[float]]:
    """
    Loads all 9 compiled DNA LOD0 meshes into Skyrim V311 1.000-scale head space and applies the
    Universal Cranial-Pivot Rig Normalizer (`hypot(dy, dz) > 1.2` -> shifts rig origin cleanly onto canonical skull base).
    """
    inv = json.loads((agydna_dir / "inventory.json").read_text(encoding="utf-8"))
    by_name = {}
    for m_info in inv["meshes"]:
        ag = read_agymesh(agydna_dir / m_info["agymesh_file"])
        verts_sky = np.c_[ag["pos"].astype(np.float64), np.ones(ag["nv"], dtype=np.float64)] @ FIT_4X3_DNA_TO_SKYRIM
        by_name[m_info["name"]] = {
            "verts_sky": verts_sky,
            "lpos": ag["lpos"],
            "lay_sky": verts_sky[ag["lpos"]],
        }

    rig_shift = [0.0, 0.0, 0.0]
    if binding is not None:
        tg_hv = by_name["head_lod0_mesh"]["verts_sky"]
        if len(tg_hv) != int(binding["dna_vertices"]):
            raise ValueError("This DNA requires a different topology binding profile")
        delta_cran = tg_hv[binding["skull_ids"]].mean(axis=0) - binding["skull_center"]
        if float(np.hypot(delta_cran[1], delta_cran[2])) > 1.2:
            rig_shift = [0.0, -float(delta_cran[1]), -float(delta_cran[2])]
            sh_vec = np.array(rig_shift, dtype=np.float64)[None, :]
            for m_val in by_name.values():
                m_val["verts_sky"] = m_val["verts_sky"] + sh_vec
                m_val["lay_sky"] = m_val["verts_sky"][m_val["lpos"]]
    return by_name, rig_shift

