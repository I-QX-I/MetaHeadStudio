"""Register the neutral ear to a measured equipment reference in NPC Head space."""
import json
import warnings

import numpy as np
from scipy import sparse
from scipy.sparse.linalg import spsolve
from scipy.spatial import cKDTree

from ear_landmarks import boundaries, measure_sides
from environment import STANDARD


def safe_fraction(points, faces, shift, weight, front):
    """Limit relocation by the triangle rotations and new creases on this head."""
    faces = faces[(weight[faces].max(axis=1)>.005) & (weight[faces].min(axis=1)<.995)]
    a,b,c = points[faces].transpose(1,0,2)
    original = np.cross(b-a,c-a)
    size = np.linalg.norm(original,axis=1)
    faces = faces[size>1.e-6]
    if len(faces)<6:
        return 0.
    base = points[faces]
    change = shift[faces]
    def normals(tri):
        cross = np.cross(tri[:,1]-tri[:,0],tri[:,2]-tri[:,0])
        return cross/np.maximum(np.linalg.norm(cross,axis=1)[:,None],1.e-12)
    n0 = normals(base)
    anterior = base[:,:,1].mean(axis=1)>front
    edges = np.sort(np.stack((faces,np.roll(faces,1,axis=1)),axis=-1).reshape(-1,2),axis=1)
    _, inverse, counts = np.unique(edges,axis=0,return_inverse=True,return_counts=True)
    order = np.argsort(inverse.ravel(),kind="stable")
    eligible = np.repeat(counts==2,counts)
    pairs = (order[eligible].reshape(-1,2)//3)
    def angles(a,b):
        return np.degrees(np.arccos(np.clip(np.sum(a*b,axis=1),-1.,1.)))
    fold = angles(n0[pairs[:,0]],n0[pairs[:,1]])
    def within(t):
        n = normals(base+t*change)
        rot = angles(n,n0)
        bend = abs(angles(n[pairs[:,0]],n[pairs[:,1]])-fold)
        areas = (rot,rot[anterior]) if anterior.any() else (rot,)
        return (rot.max()<35. and all(np.percentile(a,95)<=4.0 for a in areas)
                and (not len(bend) or np.percentile(bend,99)<=2.0))
    if within(1.):
        return 1.
    lo,hi = 0.,1.
    for _ in range(9):
        mid = .5*(lo+hi)
        if within(mid):
            lo = mid
        else:
            hi = mid
    return lo


def reference_shift(errors, height):
    """Agreeing landmarks approach their nearer target; opposite errors allow a small compromise."""
    nearest = np.abs(errors).min(axis=0)
    farthest = np.abs(errors).max(axis=0)
    midpoint = errors.mean(axis=0)
    agree = errors[0] * errors[1] > 0
    movement = np.where(agree, np.clip(midpoint, -nearest, nearest), 0.)
    # If a landmark is already aligned or the other is an unusual outlier
    # (e.g. a long pointed rim), preserve this axis. A translation toward the
    # midpoint reduces both the sum of squared errors and the worst residual.
    compromise = (~agree & (nearest > .035*height) & (farthest < .24*height)
                  & (np.abs(midpoint) > .022*height))
    allowance = np.minimum(.65*nearest, .032*height)
    movement[compromise] = np.clip(midpoint[compromise], -allowance[compromise], allowance[compromise])
    movement[0] = 0.
    compromise[0] = False
    return movement, compromise


def carry_skin(points, skin_faces, ear_ids, move, height, eye_limit, collar_top, sign):
    """Let skin slide within its surface while the ear translates as a rigid unit."""
    shift = np.zeros_like(points)
    if not np.any(move):
        return shift, np.zeros(len(points))
    ear = points[ear_ids]
    center = .5 * (ear.min(axis=0) + ear.max(axis=0))
    radius = np.linalg.norm(ear-center, axis=1).max() + 1.45*height
    active = ((np.linalg.norm(points-center, axis=1)<radius) & (points[:,1]<eye_limit)
              & (points[:,2]>collar_top) & (sign*points[:,0]>.23*np.min(sign*ear[:,0])))
    pinned = cKDTree(ear).query(points)[0] < .065*height
    free = active & ~pinned

    faces = skin_faces[free[skin_faces].any(axis=1)]
    triangles = points[faces]
    cross = np.cross(triangles[:,1]-triangles[:,0], triangles[:,2]-triangles[:,0])
    size = np.linalg.norm(cross,axis=1)
    valid = size > 1.e-6
    if not np.any(valid):
        return shift, np.zeros(len(points))
    faces, triangles, cross, size = faces[valid], triangles[valid], cross[valid], size[valid]
    ids, indices = np.unique(faces,return_inverse=True)
    indices = indices.reshape(-1,3)
    area = size*.5
    normal = cross / size[:, None]
    edges = np.roll(triangles,-1,axis=1) - np.roll(triangles,1,axis=1)
    gradient = np.cross(normal[:,None,:], edges) / size[:,None,None]
    stiffness = area[:,None,None] * (gradient @ gradient.transpose(0,2,1))
    rows = np.broadcast_to(indices[:,:,None], stiffness.shape).ravel()
    cols = np.broadcast_to(indices[:,None,:], stiffness.shape).ravel()
    lap = sparse.coo_matrix((stiffness.ravel(), (rows,cols)), shape=(len(ids),len(ids))).tocsr()
    mass = np.bincount(indices.ravel(), weights=np.repeat(area/3.,3), minlength=len(ids))

    # Penalize relative stretch and bending. The mass and triangle areas keep
    # a dense patch and a coarse patch of equal size on a comparable footing.
    bending = lap.T @ sparse.diags(1./np.maximum(mass,1.e-9)) @ lap
    scalar = lap + (.14*height)**2 * bending
    # A weak rest term anchors disconnected accessory islands.
    scalar += sparse.diags(.003*mass/height**2)
    system = sparse.kron(scalar, sparse.eye(3), format="csr")

    # The change of each triangle's normal depends on the normal component
    # of the displacement gradient. Penalizing this term lets the temple
    # retain its own broad relief as the skin slides toward the new ear root.
    directions = normal[:,:,None] * normal[:,None,:]
    blocks = stiffness[:,:,None,:,None] * directions[:,None,:,None,:]
    dofs = indices[:,:,None]*3 + np.arange(3)
    rows = np.broadcast_to(dofs[:,:,:,None,None], blocks.shape).ravel()
    cols = np.broadcast_to(dofs[:,None,None,:,:], blocks.shape).ravel()
    system += 12.*sparse.coo_matrix((blocks.ravel(),(rows,cols)),shape=system.shape).tocsr()

    unknown = np.repeat(free[ids], 3)
    rigid = np.repeat(pinned[ids], 3)
    fixed_values = np.tile(move, np.count_nonzero(pinned[ids]))
    solution = spsolve(system[unknown][:,unknown].tocsc(), -(system[unknown][:,rigid] @ fixed_values))
    if not np.isfinite(solution).all():
        return shift, np.zeros(len(points))
    shift[pinned] = move
    shift[ids[free[ids]]] = solution.reshape(-1,3)
    # The limiter checks every transition triangle in the solved domain.
    return shift, np.where(pinned,1.,np.where(free,.5,0.))


def register(points, ear_faces, skin_faces, collar, eyes, bone, gender):
    """Translate each pinna rigidly and distribute the move through surrounding skin."""
    reference = json.loads((STANDARD/"topology/ear-position-reference.json").read_bytes())["targets"][gender]
    rotation = bone[:3, :3]
    local = points @ rotation.T + bone[:3, 3]
    eyes = eyes @ rotation.T + bone[:3, 3]
    edges = sorted(boundaries(ear_faces) & boundaries(skin_faces))
    sides = measure_sides(local, (ear_faces, np.asarray(edges, dtype=int).reshape(-1, 2)))
    delta = np.zeros_like(local)
    report = {"profile":"skyrim", "reference_sha256":reference["source_sha256"], "sides":{}}
    for name, sign in (("left", -1), ("right", 1)):
        measured = sides[name]
        entry = report["sides"][name] = {"status":measured["status"]}
        if measured["status"] != "measured":
            warnings.warn(f"Keeping {name} ear: {measured['status']}", stacklevel=2)
            continue
        ear_ids = np.unique(ear_faces[np.all(sign*local[ear_faces, 0] > 0, axis=1)])
        ear = local[ear_ids]
        lo, hi = ear.min(0), ear.max(0)
        height = hi[2]-lo[2]
        eye_back = eyes[eyes[:, 0]*sign > 0, 1] - .05*height
        collar_top = local[collar, 2].max()
        inner = (sign*ear[:, 0]).min()
        if (not len(eye_back) or height < 1.e-6 or eye_back.min()-hi[1] < .30*height
                or lo[2]-collar_top < .30*height or inner < .24*height):
            entry["status"] = "kept_insufficient_clearance"
            warnings.warn(f"Keeping {name} ear: insufficient clearance for a smooth transition", stacklevel=2)
            continue
        errors = np.stack([np.asarray(reference["sides"][name][key])-measured[key]
                           for key in ("attachment_center", "outer_rim_center")])
        move, compromise = reference_shift(errors,height)
        # Bound displacement relative to the width available to carry it. Very
        # different source anatomy must not create a dent to meet a target.
        travel = min(.28*height, .50*(eye_back.min()-hi[1]), .50*(lo[2]-collar_top))
        move *= min(1., travel/max(np.linalg.norm(move), 1.e-10))
        shift, weight = carry_skin(local,skin_faces,ear_ids,move,height,eye_back.min(),collar_top,sign)
        fraction = safe_fraction(local,skin_faces,shift,weight,hi[1]-.05*height) if move.any() else 1.
        delta += fraction*shift
        entry.update(status="measured", translation_head_space=(fraction*move).tolist(), surface_fraction=fraction,
                     ear_height=float(height), compromise_axes=[axis for axis,used in zip("XYZ",compromise) if used],
                     source=measured, target=reference["sides"][name])
    return delta @ np.linalg.inv(rotation).T, report
