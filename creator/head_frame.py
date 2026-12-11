"""Place the entire registered character in the approved neutral Skyrim head frame."""
import json

import numpy as np

from environment import STANDARD


def landmarks(meshes, groups):
    head = meshes["head_lod0_mesh"]["verts_sky"]
    eyes = [meshes[name + "_lod0_mesh"]["verts_sky"].mean(axis=0) for name in ("eyeLeft", "eyeRight")]
    return np.vstack(([head[indices].mean(axis=0) for indices in groups], eyes))


def register(meshes, gender):
    profile = json.loads((STANDARD / "topology/head-frame.json").read_bytes())[gender]
    if len(meshes["head_lod0_mesh"]["verts_sky"]) != profile["vertices"]:
        raise ValueError("Register the source to the author cage before neutral head alignment")
    source = landmarks(meshes, profile["groups"])
    target = np.asarray(profile["centres"])
    centre, goal = source.mean(0), target.mean(0)
    a, b = source - centre, target - goal
    if not np.isfinite(a).all() or np.linalg.matrix_rank(a) < 3:
        raise ValueError("Invalid neutral head landmarks")
    u, singular, vt = np.linalg.svd(a.T @ b)
    if np.linalg.det(u @ vt) <= 0 or singular[-1] < singular[0] * 1e-5:
        raise ValueError("Check left/right orientation and the jaw, vault and orbital landmarks")
    scale = float(singular.sum() / np.sum(a * a))
    rotation = u @ vt
    linear = scale * rotation
    shift = goal - centre @ linear
    displacement = np.linalg.norm(source @ linear + shift - source, axis=1).max()
    span = float(np.ptp(target[:, 2]))
    # Preserve a neutral fit already within two percent of the calibrated head height.
    # This keeps fitted grooms and older artist-approved poses in their original frame.
    applied = bool(displacement > .02 * span)
    if applied:
        for part in meshes.values():
            points = part["verts_sky"] @ linear + shift
            part.update(verts_sky=points, lay_sky=points[part["lpos"]])
    else:
        linear, shift = np.eye(3), np.zeros(3)
    fitted = landmarks(meshes, profile["groups"])
    return dict(applied=applied, reference_dna=profile["dna_sha256"], linear=linear.tolist(),
                translation=shift.tolist(), scale=scale if applied else 1.,
                landmark_names=profile["names"], before=(source-target).tolist(), after=(fitted-target).tolist())
