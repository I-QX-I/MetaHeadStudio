"""Bake continuous optical weights on the joined head before rasterizing its separate UV islands."""
from pathlib import Path
import struct

import numpy as np
from scipy.ndimage import distance_transform_edt
from scipy.spatial import cKDTree

from ear_landmarks import ear_topology, connectivity
from protocol import mesh
import topology

# DDS reserved word. RGB retain the original decal correspondence. A describes optical skin coverage.
PROJECTION_TAG = b"SKW1"


def smooth(value):
    t = np.clip(value, 0., 1.)
    return t * t * (3. - 2. * t)


def surface_weights(face, size):
    guide_path = topology.carrier_for(len(face["pos"]))
    guide = mesh.parse_sse_skinned_nif(guide_path)[0]
    if not np.array_equal(connectivity(guide["tris"]), connectivity(face["tris"])):
        raise ValueError("Skin coverage needs the registered surface of this head")
    skin = face["pos"]
    ears, attachment = ear_topology(guide_path, guide)
    _, weld = np.unique(guide["pos"].round(5), axis=0, return_inverse=True)
    weld = weld.ravel()
    art = skin @ face["skin_to_bone"]["NPC Head [Head]"][:3,:3].T + face["skin_to_bone"]["NPC Head [Head]"][:3,3]
    root = np.unique(attachment)
    ear_y = np.median(art[root, 1])
    depth = np.percentile(art[:, 1], 99) - ear_y
    if depth <= 1.e-4:
        raise ValueError("Cannot measure the registered anterior face")
    # The donor's facial chart is valid anterior to the ear roots. Continue the
    # wearer's body finish over the nape, where the original face chart folds.
    front = smooth(((art[:, 1]-ear_y)/depth - .02) / .56)
    cartilage = np.zeros(len(art))
    in_ear = np.isin(weld, weld[ears])
    for sign in (-1, 1):
        ids = np.flatnonzero(in_ear & (art[:,0]*sign>0))
        anchors = art[root[art[root,0]*sign>0]]
        if not len(anchors) or not len(ids):
            continue
        height = np.ptp(anchors[:,2])
        if height > 1.e-5:
            cartilage[ids] = smooth(cKDTree(anchors).query(art[ids])[0]/(.36*height))
    native = front * (1.-cartilage)
    field_path = topology.LEGACY_UV_FIELD_NPZ if guide_path==topology.LEGACY_FACE_NIF else topology.UV_FIELD_NPZ
    with np.load(field_path) as f:
        labels, triangles = f["triangle"], f["triangles"]
        axis = ((np.arange(size)+.5)*len(labels)/size).astype(int)
        ids = labels[np.ix_(axis,axis)]
        bary = f["barycentric"][np.ix_(axis,axis)].astype(np.float32)
    # First rasterize physical weights, then bleed their nearest interior values
    # into the gutters. A UV border has no reason to become dark skin.
    inside = ids>=0
    nearest = distance_transform_edt(~inside,return_distances=False,return_indices=True)
    weights = np.column_stack((native,cartilage)).astype(np.float32)
    value = np.einsum("ijk,ijkc->ijc",bary,weights[triangles[np.maximum(ids,0)]])
    return value[tuple(nearest)].clip(0,1)


def write_projection(source, destination, face_weight):
    raw = bytearray(Path(source).read_bytes())
    h,w = struct.unpack_from("<2I",raw,12)
    if raw[:4]!=b"DDS " or struct.unpack_from("<I",raw,128)[0]!=11 or (h,w)!=face_weight.shape or len(raw)!=148+8*h*w:
        raise ValueError("Expected the registered RGBA16 face correspondence")
    raw[32:36] = PROJECTION_TAG
    tex = np.frombuffer(raw,"<u2",offset=148).reshape(h,w,4)
    tex[:,:,3] = np.rint(face_weight*65535).astype("<u2")
    Path(destination).write_bytes(raw)

