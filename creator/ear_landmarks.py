"""Measure joined ear roots and outer rims on different head tessellations."""
import hashlib

import numpy as np

from face_partitions import face_partition_rows, layout
from protocol import mesh, require


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def connectivity(tris):
    ordered = np.sort(tris, axis=1)
    return ordered[np.lexsort(ordered.T)]


def boundaries(faces):
    edges = np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 0]]])
    edges, counts = np.unique(np.sort(edges, axis=1), axis=0, return_counts=True)
    return set(map(tuple, edges[(counts == 1) & (edges[:, 0] != edges[:, 1])]))


def ear_topology(path, shape):
    """Read the labelled anatomy before any final Skyrim equipment remapping."""
    raw = path.read_bytes()
    skins = [block for block in layout(path)["blocks"] if block["type"] == "BSDismemberSkinInstance"]
    if not skins:
        return np.empty((0,3),dtype=int), np.empty((0,2),dtype=int)
    require(len(skins)==1, "Ear landmarks need a reference NIF with one partitioned face: "+path.name)
    groups = face_partition_rows(raw, skins[0])
    mask = np.isin(np.repeat([slot for _, slot in groups], shape["partition_triangle_counts"]), [43, 143])
    _, first, weld = np.unique(np.round(shape["pos"], 5), axis=0, return_index=True, return_inverse=True)
    faces = weld.ravel()[shape["tris"]]
    ears = faces[mask]
    joined = sorted(boundaries(ears) & boundaries(faces[~mask]))
    return first[ears], first[np.asarray(joined, dtype=int).reshape(-1, 2)]


def clipped_rim_center(faces, sign, band_width=.45):
    """Exact surface-area centroid of the visible-side band, including cut triangles."""
    levels = sign*faces[:, :, 0]
    distances = levels - (levels.max() - band_width)
    total = 0.
    moment = np.zeros(3)
    on_rim = distances.max(axis=1) >= 0
    for tri, d in zip(faces[on_rim], distances[on_rim]):
        polygon = []
        for i, vertex in enumerate(tri):
            prior = i-1
            if (d[i] >= 0.) != (d[prior] >= 0.):
                polygon.append(tri[prior] + (vertex-tri[prior])*(d[prior]/(d[prior]-d[i])))
            if d[i] >= 0.:
                polygon.append(vertex)
        for i in range(1, len(polygon)-1):
            a, b, c = polygon[0], polygon[i], polygon[i+1]
            double_area = np.linalg.norm(np.cross(b-a, c-a))
            total += double_area
            moment += double_area*(a+b+c)/3.
    return moment/total if total > 1.e-9 else None


def measure_sides(points, topology):
    faces, edges = (np.asarray(points, dtype=float)[indices] for indices in topology)
    results = {}
    for side, sign in (("left", -1), ("right", 1)):
        ear = faces[(sign*faces[:, :, 0] > 0).all(axis=1)]
        ring = edges[(sign*edges[:, :, 0] > 0).all(axis=1)]
        entry = results[side] = {}
        if not len(ear) or not len(ring):
            entry["status"] = "unmeasurable_no_joined_ear"
            continue
        lengths = np.linalg.norm(ring[:, 1]-ring[:, 0], axis=1)
        rim = clipped_rim_center(ear, sign)
        if lengths.sum() <= 1.e-9 or rim is None:
            entry["status"] = "unmeasurable_degenerate_ear"
            continue
        root = np.average(ring.mean(axis=1), axis=0, weights=lengths)
        entry.update(status="measured", attachment_center=root.tolist(), outer_rim_center=rim.tolist(),
                     rim_minus_attachment=(rim-root).tolist())
    return results


def compare(authored, reference):
    result = {}
    for side, target in reference.items():
        actual = authored[side]
        if actual["status"] == target["status"] == "measured":
            result[side] = {name: (np.asarray(actual[name])-target[name]).tolist()
                            for name in ("attachment_center", "outer_rim_center", "rim_minus_attachment")}
    return result


def authored_position(face_path, shape, head_points):
    from environment import STANDARD
    import topology
    carrier = topology.FACE_NIF if (len(shape["pos"]) != 22676 and topology.FACE_NIF.is_file()) else (STANDARD/"carrier/DiaoChanForkV106/DCF85_MetaHead.nif")
    standard = mesh.parse_sse_skinned_nif(carrier)[0]
    require(np.array_equal(connectivity(standard["tris"]), connectivity(shape["tris"])),
            "Measuring ear landmarks requires registered face connectivity")
    return dict(face_nif_sha256=digest(face_path), frame="NPC Head [Head]", units="Skyrim units",
                attachment="length-weighted center of shared ear/skin boundary edges",
                rim="area-weighted center of outer 0.45-unit band, clipped at triangle boundaries",
                sides=measure_sides(head_points, ear_topology(carrier, standard)), references={})
